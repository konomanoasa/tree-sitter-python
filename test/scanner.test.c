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
  if (token == TOK_NEWLINE) valid[TOK_BLOCK_NEWLINE] = true;
  return scan_with_symbols(scanner, text, valid, token, end);
}

static bool scan_in_recovery(
  Scanner *scanner,
  const char *text,
  enum Token token,
  unsigned end
) {
  bool valid[TOKEN_COUNT];
  for (unsigned i = 0; i < TOKEN_COUNT; ++i) valid[i] = true;
  return scan_with_symbols(scanner, text, valid, token, end);
}

static bool scan_first_line(Scanner *scanner, const char *text, unsigned end) {
  return scan(scanner, text, TOK_INDENT, end) &&
    scan(scanner, text + end, TOK_FIRST_LINE_START, 0);
}

static void
recovery_recognizes_existing_indent_levels_and_kinds_of_line_start(void) {
  Scanner scanner = {0};
  assert(!scan_in_recovery(&scanner, "    pass", TOK_INDENT, 4));
  assert(scan_first_line(&scanner, "    pass", 4));
  assert(scan_in_recovery(&scanner, "\r\n    x", TOK_NEWLINE, 2));
  assert(scan_in_recovery(&scanner, "    x", TOK_LINE_START, 4));
  assert(scan_in_recovery(&scanner, "\n    else:", TOK_NEWLINE, 1));
  assert(scan_in_recovery(&scanner, "    else:", TOK_CLAUSE_START, 4));
  assert(scan_in_recovery(&scanner, "\ny", TOK_NEWLINE, 1));
  assert(scan_in_recovery(&scanner, "y", TOK_DEDENT, 0));
  assert(scan_in_recovery(&scanner, "y", TOK_OUTER_LINE_START, 0));
  assert(scan_in_recovery(&scanner, "", TOK_NEWLINE, 0));
  assert(!scan_in_recovery(&scanner, "", TOK_NEWLINE, 0));
}

static void a_clause_line_is_told_by_its_first_word(void) {
  static const struct {
    const char *text;
    enum Token token;
  } cases[] = {
    {"else:", TOK_CLAUSE_START},
    {")else:", TOK_CLAUSE_START},
    {"( \\finally:", TOK_CLAUSE_START},
    {"else_ = a", TOK_LINE_START},
    {"(a) else:", TOK_LINE_START},
    {"('else')", TOK_LINE_START},
    {"(\"except\")", TOK_LINE_START},
    {") # else", TOK_LINE_START},
    {")\nelse:", TOK_LINE_START},
    {")", TOK_LINE_START},
  };
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner scanner = {0};
    assert(scan_in_recovery(&scanner, cases[i].text, cases[i].token, 0));
  }
}

static void recovery_tells_a_line_end_by_the_next_line_of_code(void) {
  static const struct {
    bool open;
    const char *text;
    enum Token token;
  } cases[] = {
    {false, "\n    x", TOK_NEWLINE},
    {false, "\n        x", TOK_BLOCK_NEWLINE},
    {false, "\n\n# c\n        x", TOK_BLOCK_NEWLINE},
    {false, "\n        # c\n    x", TOK_NEWLINE},
    {false, "\n        ", TOK_NEWLINE},
    {false, "", TOK_NEWLINE},
    {true, "\n    x", TOK_NEWLINE},
    {true, "\nx", TOK_NEWLINE},
    {true, "\n\n        # c\n    x", TOK_NEWLINE},
    {true, "\n        ", TOK_NEWLINE},
    {true, "", TOK_NEWLINE},
    {true, "\n        x", TOK_SPACE},
    {true, "\n    )", TOK_SPACE},
    {true, "\n\n# c\n    )", TOK_SPACE},
  };
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner scanner = {0};
    assert(scan_first_line(&scanner, "    if", 4));
    if (cases[i].open) assert(scan(&scanner, "(", TOK_OPEN_PAREN, 1));
    unsigned end = cases[i].text[0] ? 1 : 0;
    assert(scan_in_recovery(&scanner, cases[i].text, cases[i].token, end));
  }
}

static void recovery_takes_a_deeper_line_for_a_body_only_after_a_header(void) {
  static const struct {
    const char *line;
    enum Token start;
    bool header;
  } cases[] = {
    {"async", TOK_LINE_START, true},
    {"case", TOK_LINE_START, true},
    {"class", TOK_LINE_START, true},
    {"def", TOK_LINE_START, true},
    {"elif", TOK_CLAUSE_START, true},
    {"else", TOK_CLAUSE_START, true},
    {"except", TOK_CLAUSE_START, true},
    {"finally", TOK_CLAUSE_START, true},
    {"for", TOK_LINE_START, true},
    {"if", TOK_LINE_START, true},
    {"match", TOK_LINE_START, true},
    {"try", TOK_LINE_START, true},
    {"while", TOK_LINE_START, true},
    {"with", TOK_LINE_START, true},
    {") if", TOK_LINE_START, true},
    {"iff", TOK_LINE_START, false},
    {"i", TOK_LINE_START, false},
    {"'if", TOK_LINE_START, false},
    {"return", TOK_LINE_START, false},
    {":", TOK_LINE_START, false},
  };
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner scanner = {0};
    enum Token end = cases[i].header ? TOK_BLOCK_NEWLINE : TOK_NEWLINE;
    assert(scan_in_recovery(&scanner, cases[i].line, cases[i].start, 0));
    assert(scan_in_recovery(&scanner, "\n  x", end, 1));
  }
}

static void recovery_takes_the_line_after_a_try_body_for_a_header(void) {
  Scanner scanner = {0};
  assert(scan_first_line(&scanner, "  x", 2));
  assert(scan(&scanner, "\n", TOK_NEWLINE, 1));
  assert(scan(&scanner, "exept:", TOK_DEDENT, 0));
  assert(scan(&scanner, "exept:", TOK_OUTER_LINE_START, 0));
  assert(scan_in_recovery(&scanner, "\n  y", TOK_BLOCK_NEWLINE, 1));
}

static void an_open_bracket_goes_on_only_with_a_line_that_can_follow(void) {
  static const struct {
    const char *text;
    enum Token taken;
    unsigned end;
  } cases[] = {
    {"\n    or", TOK_KEYWORD_OR, 5},
    {"\n\n  or", TOK_KEYWORD_OR, 4},
    {"\n    x", TOK_IDENTIFIER, 5},
    {"\n    or", TOK_IDENTIFIER, 0},
    {"\n    order", TOK_KEYWORD_OR, 0},
    {"\n\n  x", TOK_KEYWORD_OR, 0},
    {"\n        x", TOK_KEYWORD_OR, 9},
    {"\n    b''", TOK_KEYWORD_OR, 5},
    {"\n    1", TOK_KEYWORD_OR, 5},
    {"\n    )", TOK_KEYWORD_OR, 5},
    {"\n    # c", TOK_KEYWORD_OR, 5},
    {"\n    x", TOK_FUTURE_FEATURE_START, 5},
  };
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner scanner = {0};
    assert(scan_first_line(&scanner, "    (", 4));
    assert(scan(&scanner, "(", TOK_OPEN_PAREN, 1));
    bool valid[TOKEN_COUNT] = {[TOK_SPACE] = true};
    valid[cases[i].taken] = true;
    const char *text = cases[i].text;
    unsigned end = cases[i].end;
    assert(
      scan_with_symbols(&scanner, text, valid, TOK_SPACE, end) == (end > 0)
    );
  }
}

static void
the_end_of_a_file_ends_its_line_where_the_grammar_takes_no_newline(void) {
  static const struct {
    bool open;
    bool header;
    const char *text;
    enum Token token;
    unsigned end;
  } cases[] = {
    {false, true, "\n\n# c\n  x", TOK_BLOCK_NEWLINE, 1},
    {false, true, "\n\n# c\n  ", TOK_NEWLINE, 1},
    {false, true, "", TOK_NEWLINE, 0},
    {false, false, "\n\n  x", TOKEN_COUNT, 0},
    {false, false, "\n", TOK_NEWLINE, 1},
    {false, false, "", TOK_NEWLINE, 0},
    {true, false, "\n\n  x", TOK_SPACE, 4},
    {true, false, "\n\n  ", TOK_NEWLINE, 1},
    {true, false, "", TOK_NEWLINE, 0},
  };
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner scanner = {0};
    assert(scan(&scanner, "a", TOK_LINE_START, 0));
    if (cases[i].open) assert(scan(&scanner, "(", TOK_OPEN_PAREN, 1));
    bool valid[TOKEN_COUNT] = {
      [TOK_SPACE] = true,
      [TOK_BLOCK_NEWLINE] = cases[i].header
    };
    assert(
      scan_with_symbols(
        &scanner,
        cases[i].text,
        valid,
        cases[i].token,
        cases[i].end
      ) == (cases[i].token != TOKEN_COUNT)
    );
  }
}

static void
the_end_of_a_file_ends_a_block_that_still_needs_one_kind_of_line(void) {
  static const struct {
    bool same;
    bool outer;
    const char *text;
    bool scanned;
  } cases[] = {
    {true, false, "", true},
    {false, true, "", true},
    {true, true, "", false},
    {false, false, "", false},
    {true, false, "x", false},
    {false, true, "x", false},
  };
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner scanner = {0};
    assert(scan_first_line(&scanner, "  a", 2));
    assert(scan(&scanner, "\n", TOK_NEWLINE, 1));
    bool valid[TOKEN_COUNT] = {
      [TOK_LINE_START] = cases[i].same,
      [TOK_OUTER_LINE_START] = cases[i].outer
    };
    assert(
      scan_with_symbols(&scanner, cases[i].text, valid, TOK_DEDENT, 0) ==
      cases[i].scanned
    );
  }
}

static void a_line_end_in_the_grammar_drops_open_brackets_and_fields(void) {
  Scanner scanner = {0};
  assert(scan(&scanner, "(f'", TOK_LINE_START, 0));
  assert(scan(&scanner, "(", TOK_OPEN_PAREN, 1));
  assert(scan(&scanner, "f'", TOK_FORMAT_PREFIX, 1));
  assert(scan(&scanner, "'", TOK_STRING_OPEN, 1));
  assert(scan(&scanner, "{", TOK_FIELD_OPEN, 1));
  assert(scan(&scanner, "\n", TOK_NEWLINE, 1));
  assert(scan(&scanner, "x", TOK_LINE_START, 0));
  assert(!scan(&scanner, "}", TOK_FIELD_CLOSE, 1));
  assert(scan_in_recovery(&scanner, "\n    y", TOK_NEWLINE, 1));
}

static void a_closing_bracket_in_recovery_leaves_the_brackets_open(void) {
  Scanner scanner = {0};
  assert(scan(&scanner, "(", TOK_LINE_START, 0));
  assert(scan(&scanner, ")", TOK_CLOSE_PAREN, 1));
  assert(scan(&scanner, "(", TOK_OPEN_PAREN, 1));
  assert(scan_in_recovery(&scanner, "]", TOK_CLOSE_BRACKET, 1));
  assert(scan_in_recovery(&scanner, "\n    x", TOK_SPACE, 1));
  assert(scan(&scanner, ")", TOK_CLOSE_PAREN, 1));
  assert(scan_in_recovery(&scanner, "\n    x", TOK_NEWLINE, 1));
}

static void tab_indented_suite_restores_its_columns_and_dedent(void) {
  Scanner *scanner = tree_sitter_python_external_scanner_create();
  assert(scan(scanner, "\tpass", TOK_INDENT, 1));
  char state[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
  unsigned length =
    tree_sitter_python_external_scanner_serialize(scanner, state);
  tree_sitter_python_external_scanner_deserialize(scanner, NULL, 0);
  tree_sitter_python_external_scanner_deserialize(scanner, state, length);
  assert(scan(scanner, "pass", TOK_FIRST_LINE_START, 0));
  assert(scan(scanner, "\r\n", TOK_NEWLINE, 2));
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
    assert(scan_first_line(&scanner, line, depth));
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
    assert(scan_first_line(&restored, line, depth));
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
    assert(scan_first_line(&scanner, line, depth));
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
  assert(scan(&restored, line, TOK_OUTER_LINE_START, full_depth - 1));
  assert(scan(&restored, "'", TOK_STRING_OPEN, 1));
  assert(restored.frames[restored.count - 1].flags == 0);
}

static void mixed_indentation_compares_both_columns_after_restore(void) {
  Scanner scanner = {0};
  assert(scan_first_line(&scanner, "  \t\tpass", 4));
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

static void a_debug_marker_is_rejected_in_a_restored_third_field(void) {
  Scanner scanner = {0};
  assert(scan(&scanner, "f'", TOK_LINE_START, 0));
  assert(scan(&scanner, "f'", TOK_FORMAT_PREFIX, 1));
  assert(scan(&scanner, "'", TOK_STRING_OPEN, 1));
  for (unsigned depth = 1; depth <= 2; ++depth) {
    assert(scan(&scanner, "{", TOK_FIELD_OPEN, 1));
    assert(scan(&scanner, "=}", TOK_DEBUG_EQUAL, 1));
    assert(!scan(&scanner, "==", TOK_DEBUG_EQUAL, 0));
    assert(scan(&scanner, ":", TOK_FORMAT_COLON, 1));
  }
  assert(scan(&scanner, "{", TOK_FIELD_OPEN, 1));

  char state[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
  unsigned length =
    tree_sitter_python_external_scanner_serialize(&scanner, state);
  Scanner restored = {0};
  tree_sitter_python_external_scanner_deserialize(&restored, state, length);
  assert(!scan(&restored, "=}", TOK_DEBUG_EQUAL, 0));
  assert(scan(&restored, "f\"", TOK_FORMAT_PREFIX, 1));
  assert(scan(&restored, "\"", TOK_STRING_OPEN, 1));
  assert(scan(&restored, "{", TOK_FIELD_OPEN, 1));
  assert(scan(&restored, "=}", TOK_DEBUG_EQUAL, 1));
}

static void a_string_end_in_a_nested_format_spec_closes_the_open_fields(void) {
  for (unsigned quoted = 0; quoted < 2; ++quoted) {
    Scanner scanner = {0};
    assert(scan(&scanner, "f'", TOK_LINE_START, 0));
    assert(scan(&scanner, "f'", TOK_FORMAT_PREFIX, 1));
    assert(scan(&scanner, "'", TOK_STRING_OPEN, 1));
    for (unsigned depth = 1; depth <= 2; ++depth) {
      assert(scan(&scanner, "{", TOK_FIELD_OPEN, 1));
      assert(scan(&scanner, ":", TOK_FORMAT_COLON, 1));
    }
    if (quoted) assert(scan_in_recovery(&scanner, "'", TOK_STRING_CLOSE, 1));
    assert(scan_in_recovery(&scanner, "\n", TOK_NEWLINE, 1));
    assert(scan_in_recovery(&scanner, "y", TOK_LINE_START, 0));
  }
}

int main(void) {
  recovery_recognizes_existing_indent_levels_and_kinds_of_line_start();
  a_clause_line_is_told_by_its_first_word();
  recovery_tells_a_line_end_by_the_next_line_of_code();
  recovery_takes_a_deeper_line_for_a_body_only_after_a_header();
  recovery_takes_the_line_after_a_try_body_for_a_header();
  an_open_bracket_goes_on_only_with_a_line_that_can_follow();
  the_end_of_a_file_ends_its_line_where_the_grammar_takes_no_newline();
  the_end_of_a_file_ends_a_block_that_still_needs_one_kind_of_line();
  a_line_end_in_the_grammar_drops_open_brackets_and_fields();
  a_closing_bracket_in_recovery_leaves_the_brackets_open();
  tab_indented_suite_restores_its_columns_and_dedent();
  indentation_and_replacement_fields_share_the_serialized_limit();
  a_prefix_applies_only_to_the_quote_that_follows_it();
  mixed_indentation_compares_both_columns_after_restore();
  radix_prefix_requires_a_complete_digit_run();
  grouped_delimiters_restore_at_the_depth_limit();
  literal_tokens_respect_the_requested_symbols();
  a_debug_marker_is_rejected_in_a_restored_third_field();
  a_string_end_in_a_nested_format_spec_closes_the_open_fields();
  return 0;
}
