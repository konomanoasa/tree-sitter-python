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

static bool
scan_stray_indentation(Scanner *scanner, const char *text, unsigned end) {
  const bool valid[TOKEN_COUNT] = {[TOK_LINE_START] = true};
  return scan_with_symbols(scanner, text, valid, TOK_RECOVERY, end);
}

static bool same_state(Scanner *first, Scanner *second) {
  char states[2][TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
  unsigned length =
    tree_sitter_python_external_scanner_serialize(first, states[0]);
  return length ==
    tree_sitter_python_external_scanner_serialize(second, states[1]) &&
    memcmp(states[0], states[1], length) == 0;
}

static void
recovery_recognizes_existing_indent_levels_and_kinds_of_line_start(void) {
  Scanner scanner = {0};
  assert(scan_in_recovery(&scanner, "  pass", TOK_RECOVERY, 2));
  assert(scan_in_recovery(&scanner, "pass", TOK_LINE_START, 0));
  assert(scan_in_recovery(&scanner, "\n    pass", TOK_BLOCK_NEWLINE, 1));
  assert(scan_first_line(&scanner, "    pass", 4));
  assert(scan_in_recovery(&scanner, "\r\n    x", TOK_NEWLINE, 2));
  assert(scan_in_recovery(&scanner, "    x", TOK_LINE_START, 4));
  assert(scan_in_recovery(&scanner, "\n    else:", TOK_NEWLINE, 1));
  assert(scan_in_recovery(&scanner, "    else:", TOK_CLAUSE_START, 4));
  assert(scan_in_recovery(&scanner, "\ny", TOK_NEWLINE, 1));
  assert(scan_in_recovery(&scanner, "y", TOK_DEDENT, 0));
  assert(scan_in_recovery(&scanner, "y", TOK_OUTER_LINE_START, 0));
}

static void recovery_starts_a_line_after_the_code_and_after_each_dedent(void) {
  Scanner scanner = {0};
  assert(scan_first_line(&scanner, "    a", 4));
  assert(scan_in_recovery(&scanner, "", TOK_NEWLINE, 0));
  assert(scan_in_recovery(&scanner, "", TOK_LINE_START, 0));
  assert(scan_in_recovery(&scanner, "", TOK_DEDENT, 0));
  assert(!scan(&scanner, "", TOK_LINE_START, 0));
  assert(scan_in_recovery(&scanner, "", TOK_LINE_START, 0));
  char state[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
  unsigned length =
    tree_sitter_python_external_scanner_serialize(&scanner, state);
  Scanner restored = {0};
  tree_sitter_python_external_scanner_deserialize(&restored, state, length);
  assert(!scan_in_recovery(&restored, "", TOK_LINE_START, 0));
}

static void a_line_that_fits_no_level_starts_after_its_indentation(void) {
  static const struct {
    const char *text;
    unsigned end;
  } cases[] = {
    {"      x", 6},
    {"  x", 2},
    {"\tx", 1},
  };
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner scanner = {0};
    assert(scan_first_line(&scanner, "    a", 4));
    assert(scan(&scanner, "\n", TOK_NEWLINE, 1));
    assert(scan_stray_indentation(&scanner, cases[i].text, cases[i].end));
    char state[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
    unsigned length =
      tree_sitter_python_external_scanner_serialize(&scanner, state);
    Scanner restored = {0};
    tree_sitter_python_external_scanner_deserialize(&restored, state, length);
    assert(scan(&restored, "x", TOK_LINE_START, 0));
    assert(scan(&restored, "\n", TOK_NEWLINE, 1));
    assert(scan(&restored, "    y", TOK_LINE_START, 4));
  }
  Scanner scanner = {0};
  assert(!scan_stray_indentation(&scanner, "  \\\nx", 2));
}

static void a_body_is_deeper_than_a_line_that_fits_no_level(void) {
  static const struct {
    const char *text;
    enum Token token;
  } cases[] = {
    {"\n    c", TOK_NEWLINE},
    {"\n      c", TOK_NEWLINE},
    {"\n       c", TOK_BLOCK_NEWLINE},
  };
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner scanner = {0};
    assert(scan_first_line(&scanner, "  a", 2));
    assert(scan(&scanner, "\n", TOK_NEWLINE, 1));
    assert(scan_stray_indentation(&scanner, "      b", 6));
    char state[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
    unsigned length =
      tree_sitter_python_external_scanner_serialize(&scanner, state);
    Scanner restored = {0};
    tree_sitter_python_external_scanner_deserialize(&restored, state, length);
    assert(scan(&restored, "b", TOK_LINE_START, 0));
    assert(scan_in_recovery(&restored, cases[i].text, cases[i].token, 1));
    assert(scan(&restored, "  d", TOK_LINE_START, 2));
    assert(scan_in_recovery(&restored, "\n   e", TOK_BLOCK_NEWLINE, 1));
  }
}

static void a_line_after_a_broken_header_has_its_own_depth_and_kind(void) {
  static const struct {
    const char *header;
    const char *line;
    const char *rest;
    enum Token token;
    unsigned end;
  } cases[] = {
    {"if", "\n  a", "\n  b", TOK_NEWLINE, 1},
    {"if", "\n  a", "\n   b", TOK_BLOCK_NEWLINE, 1},
    {"if", "\n  @a", "", TOK_LINE_START, 0},
    {"@", "\n  a", "", TOK_NEWLINE, 0},
  };
  const bool valid[TOKEN_COUNT] = {
    [TOK_LINE_START] = true,
    [TOK_BLOCK_NEWLINE] = true
  };
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner scanner = {0};
    assert(scan(&scanner, cases[i].header, TOK_LINE_START, 0));
    assert(
      scan_with_symbols(&scanner, cases[i].line, valid, TOK_LINE_START, 3)
    );
    assert(
      scan_in_recovery(&scanner, cases[i].rest, cases[i].token, cases[i].end)
    );
  }
}

static void
a_line_at_an_outer_level_ends_each_deeper_block_even_if_none_can_end(void) {
  const enum Token accepted[] = {TOK_LINE_START, TOK_INDENT, TOK_CLAUSE_START};
  for (unsigned i = 0; i < sizeof(accepted) / sizeof(*accepted); ++i) {
    Scanner scanner = {0};
    assert(scan_first_line(&scanner, "  a", 2));
    assert(scan(&scanner, "\n", TOK_NEWLINE, 1));
    assert(scan_first_line(&scanner, "    b", 4));
    assert(scan(&scanner, "\n", TOK_NEWLINE, 1));
    assert(scan_first_line(&scanner, "      c", 6));
    assert(scan(&scanner, "\n  d", TOK_NEWLINE, 1));
    bool valid[TOKEN_COUNT] = {false};
    valid[accepted[i]] = true;
    assert(scan_with_symbols(&scanner, "  d", valid, TOK_DEDENT, 0));
    assert(scan_with_symbols(&scanner, "  d", valid, TOK_DEDENT, 0));
    assert(scan(&scanner, "  d", TOK_OUTER_LINE_START, 2));
    assert(scan(&scanner, "\n@e", TOK_NEWLINE, 1));
    assert(scan_with_symbols(&scanner, "@e", valid, TOK_DEDENT, 0));
    assert(scan(&scanner, "@e", TOK_OUTER_LINE_START, 0));
  }
}

static void a_line_start_is_read_even_if_the_grammar_takes_none(void) {
  static const struct {
    const char *text;
    enum Token token;
  } cases[] = {
    {"  x", TOK_LINE_START},
    {"  *x", TOK_LINE_START},
    {"  else:", TOK_CLAUSE_START},
  };
  const bool valid[TOKEN_COUNT] = {[TOK_INDENT] = true};
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner scanner = {0};
    assert(scan_first_line(&scanner, "  a", 2));
    assert(scan(&scanner, "\n", TOK_NEWLINE, 1));
    const char *text = cases[i].text;
    assert(scan_with_symbols(&scanner, text, valid, cases[i].token, 2));
  }
}

static void empty_lines_before_a_line_are_one_token(void) {
  static const struct {
    const char *text;
    unsigned end;
  } cases[] = {
    {"\nx", 1},
    {"\n\nx", 2},
    {"\n  \n\r\n    x", 6},
    {"\n\n    # c", 6},
    {"\n\n    ", 2},
  };
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner scanner = {0};
    assert(scan(&scanner, cases[i].text, TOK_SPACE, cases[i].end));
    assert(scan_in_recovery(&scanner, cases[i].text, TOK_SPACE, cases[i].end));
  }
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
    {true, "\n    @", TOK_NEWLINE},
    {true, "\n        return", TOK_NEWLINE},
    {true, "\n        x", TOK_RECOVERY},
    {true, "\n    $", TOK_RECOVERY},
    {true, "\n    )", TOK_SPACE},
    {true, "\n\n# c\n    )", TOK_SPACE},
  };
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner scanner = {0};
    assert(scan_first_line(&scanner, "    a", 4));
    if (cases[i].open) assert(scan(&scanner, "(", TOK_OPEN_PAREN, 1));
    unsigned end = cases[i].text[0] ? 1 : 0;
    assert(scan_in_recovery(&scanner, cases[i].text, cases[i].token, end));
  }
}

static void recovery_joins_lines_without_code_to_the_line_before_them(void) {
  Scanner scanner = {0};
  assert(scan_first_line(&scanner, "    (", 4));
  assert(scan(&scanner, "(", TOK_OPEN_PAREN, 1));
  assert(scan_in_recovery(&scanner, "\n# c\n        x", TOK_RECOVERY, 1));
  char state[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
  unsigned length =
    tree_sitter_python_external_scanner_serialize(&scanner, state);
  Scanner restored = {0};
  tree_sitter_python_external_scanner_deserialize(&restored, state, length);
  assert(scan_in_recovery(&restored, "\n\n    y", TOK_RECOVERY, 1));
  assert(scan_in_recovery(&restored, "\n    y", TOK_RECOVERY, 1));
  assert(scan_in_recovery(&restored, "\n    y", TOK_NEWLINE, 1));
  assert(scan(&scanner, "\n", TOK_NEWLINE, 1));
  assert(scan(&scanner, "\\\n    y", TOK_LINE_START, 0));
}

static void
the_first_line_end_in_brackets_is_a_token_if_the_grammar_takes_the_line(void) {
  enum Place { BEFORE_ITEM, AFTER_ITEM };
  static const struct {
    enum Place place;
    const char *text;
    enum Token token;
    unsigned end;
    bool scanned;
  } cases[] = {
    {BEFORE_ITEM, "\n  x", TOK_SPACE, 3, true},
    {BEFORE_ITEM, "\n  (", TOK_SPACE, 3, true},
    {BEFORE_ITEM, "\n  -x", TOK_SPACE, 3, true},
    {BEFORE_ITEM, "\nx", TOK_SPACE, 1, true},
    {BEFORE_ITEM, "\n(", TOK_OPEN_PAREN, 2, true},
    {BEFORE_ITEM, "\n-x", TOK_SPACE, 0, false},
    {BEFORE_ITEM, "\n  'a'", TOK_STRING_OPEN, 4, true},
    {BEFORE_ITEM, "\n  1", TOK_DECIMAL_INTEGER_START, 3, true},
    {BEFORE_ITEM, "\n  if", TOK_KEYWORD_IF, 5, true},
    {BEFORE_ITEM, "\n  return", TOK_KEYWORD_RETURN, 9, true},
    {BEFORE_ITEM, "\n  # c\n", TOK_COMMENT_START, 4, true},
    {BEFORE_ITEM, "\n  )", TOK_CLOSE_PAREN, 4, true},
    {AFTER_ITEM, "\n  if", TOK_SPACE, 3, true},
    {AFTER_ITEM, "\nif", TOK_SPACE, 1, true},
    {AFTER_ITEM, "\n  + x", TOK_SPACE, 3, true},
    {AFTER_ITEM, "\n  'a'", TOK_SPACE, 3, true},
    {AFTER_ITEM, "\n  r'a'", TOK_SPACE, 3, true},
    {AFTER_ITEM, "\n  b'a'", TOK_BYTES_PREFIX, 4, true},
    {AFTER_ITEM, "\n  x", TOK_IDENTIFIER, 4, true},
    {AFTER_ITEM, "\nx", TOK_SPACE, 0, false},
    {AFTER_ITEM, "\n  {", TOK_OPEN_BRACE, 4, true},
    {AFTER_ITEM, "\n  return", TOK_SPACE, 0, false},
  };
  static const bool valid[][TOKEN_COUNT] = {
    [BEFORE_ITEM] =
      {[TOK_IDENTIFIER] = true,
        [TOK_OPEN_PAREN] = true,
        [TOK_CLOSE_PAREN] = true,
        [TOK_COMMENT_START] = true},
    [AFTER_ITEM] = {
      [TOK_KEYWORD_IF] = true,
      [TOK_STRING_OPEN] = true,
      [TOK_TEXT_PREFIX] = true,
      [TOK_CLOSE_PAREN] = true
    },
  };
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner scanner = {0};
    assert(scan(&scanner, "(", TOK_LINE_START, 0));
    assert(scan(&scanner, "(", TOK_OPEN_PAREN, 1));
    assert(
      scan_with_symbols(
        &scanner,
        cases[i].text,
        valid[cases[i].place],
        cases[i].token,
        cases[i].end
      ) == cases[i].scanned
    );
  }
}

static void each_statement_has_one_line_end_token_in_its_brackets(void) {
  Scanner scanner = {0};
  assert(scan(&scanner, "(", TOK_LINE_START, 0));
  for (unsigned i = 0; i < 2; ++i) {
    assert(scan(&scanner, "(", TOK_OPEN_PAREN, 1));
    assert(scan(&scanner, "\n  -(", TOK_SPACE, 3));
    assert(scan(&scanner, "(", TOK_OPEN_PAREN, 1));
    char state[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
    unsigned length =
      tree_sitter_python_external_scanner_serialize(&scanner, state);
    Scanner restored = {0};
    tree_sitter_python_external_scanner_deserialize(&restored, state, length);
    assert(!scan(&restored, "\n  -x", TOK_SPACE, 3));
    assert(scan(&restored, ")", TOK_CLOSE_PAREN, 1));
    assert(!scan(&restored, "\n  -x", TOK_SPACE, 3));
    assert(scan(&restored, "\n  )", TOK_CLOSE_PAREN, 4));
    scanner = restored;
  }
}

static void a_later_line_end_in_brackets_is_read_with_the_next_token(void) {
  static const struct {
    const char *text;
    enum Token token;
    unsigned end;
    bool scanned;
  } cases[] = {
    {"\n    or", TOK_KEYWORD_OR, 7, true},
    {"\r\n\n  \n  or", TOK_KEYWORD_OR, 10, true},
    {"\n    x", TOK_IDENTIFIER, 6, true},
    {"\n    '", TOK_STRING_OPEN, 6, true},
    {"\n    # c\n", TOK_COMMENT_START, 6, true},
    {"\n)", TOK_CLOSE_PAREN, 2, true},
    {"\n    or", TOK_IDENTIFIER, 0, false},
    {"\n    x", TOK_KEYWORD_OR, 0, false},
    {"\n     +", TOK_KEYWORD_OR, 0, false},
  };
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner scanner = {0};
    assert(scan_first_line(&scanner, "    (", 4));
    assert(scan(&scanner, "(", TOK_OPEN_PAREN, 1));
    assert(scan(&scanner, "\n     -x", TOK_SPACE, 6));
    enum Token token = cases[i].token;
    bool valid[TOKEN_COUNT] = {false};
    valid[token] = true;
    const char *text = cases[i].text;
    assert(
      scan_with_symbols(&scanner, text, valid, token, cases[i].end) ==
      cases[i].scanned
    );
  }
}

static void
the_next_line_in_brackets_starts_an_item_where_the_grammar_takes_none(void) {
  static const struct {
    const char *text;
    enum Token token;
    unsigned end;
  } cases[] = {
    {"\n(", TOK_OPEN_PAREN, 2},
    {"\n[", TOK_OPEN_BRACKET, 2},
    {"\n{", TOK_OPEN_BRACE, 2},
    {"\n1", TOK_DECIMAL_INTEGER_START, 1},
    {"\n0x1", TOK_BASED_INTEGER_START, 1},
    {"\n1.", TOK_FLOAT_START, 1},
    {"\n01else", TOK_LEADING_ZERO_FLOAT_START, 1},
    {"\n1j", TOK_IMAGINARY_START, 1},
    {"\nr'", TOK_TEXT_PREFIX, 2},
    {"\nb'", TOK_BYTES_PREFIX, 2},
    {"\nf'", TOK_FORMAT_PREFIX, 2},
    {"\nt'", TOK_TEMPLATE_PREFIX, 2},
    {"\n'", TOK_STRING_OPEN, 2},
  };
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner scanner = {0};
    assert(scan(&scanner, "(", TOK_LINE_START, 0));
    assert(scan(&scanner, "(", TOK_OPEN_PAREN, 1));
    const bool valid[TOKEN_COUNT] = {[TOK_CLOSE_PAREN] = true};
    const char *text = cases[i].text;
    Scanner same_line = scanner;
    assert(!scan_with_symbols(&same_line, text + 1, valid, TOKEN_COUNT, 0));
    assert(
      scan_with_symbols(&scanner, text, valid, cases[i].token, cases[i].end)
    );
  }
}

static void the_first_word_tells_how_a_deeper_line_goes_on_in_brackets(void) {
  enum Use { STATEMENT, EXPRESSION, ITEM };
  static const struct {
    const char *text;
    enum Token token;
    enum Use use;
  } cases[] = {
    {"\n  assert", TOK_KEYWORD_ASSERT, STATEMENT},
    {"\n  break", TOK_KEYWORD_BREAK, STATEMENT},
    {"\n  case", TOK_KEYWORD_CASE, STATEMENT},
    {"\n  class", TOK_KEYWORD_CLASS, STATEMENT},
    {"\n  continue", TOK_KEYWORD_CONTINUE, STATEMENT},
    {"\n  def", TOK_KEYWORD_DEF, STATEMENT},
    {"\n  del", TOK_KEYWORD_DEL, STATEMENT},
    {"\n  elif", TOK_KEYWORD_ELIF, STATEMENT},
    {"\n  except", TOK_KEYWORD_EXCEPT, STATEMENT},
    {"\n  finally", TOK_KEYWORD_FINALLY, STATEMENT},
    {"\n  global", TOK_KEYWORD_GLOBAL, STATEMENT},
    {"\n  import", TOK_KEYWORD_IMPORT, STATEMENT},
    {"\n  nonlocal", TOK_KEYWORD_NONLOCAL, STATEMENT},
    {"\n  pass", TOK_KEYWORD_PASS, STATEMENT},
    {"\n  raise", TOK_KEYWORD_RAISE, STATEMENT},
    {"\n  return", TOK_KEYWORD_RETURN, STATEMENT},
    {"\n  try", TOK_KEYWORD_TRY, STATEMENT},
    {"\n  while", TOK_KEYWORD_WHILE, STATEMENT},
    {"\n  with", TOK_KEYWORD_WITH, STATEMENT},
    {"\n  and", TOK_KEYWORD_AND, EXPRESSION},
    {"\n  as", TOK_KEYWORD_AS, EXPRESSION},
    {"\n  async", TOK_KEYWORD_ASYNC, EXPRESSION},
    {"\n  else", TOK_KEYWORD_ELSE, EXPRESSION},
    {"\n  for", TOK_KEYWORD_FOR, EXPRESSION},
    {"\n  from", TOK_KEYWORD_FROM, EXPRESSION},
    {"\n  if", TOK_KEYWORD_IF, EXPRESSION},
    {"\n  in", TOK_KEYWORD_IN, EXPRESSION},
    {"\n  is", TOK_KEYWORD_IS, EXPRESSION},
    {"\n  or", TOK_KEYWORD_OR, EXPRESSION},
    {"\n  False", TOK_KEYWORD_FALSE, ITEM},
    {"\n  None", TOK_KEYWORD_NONE, ITEM},
    {"\n  True", TOK_KEYWORD_TRUE, ITEM},
    {"\n  await", TOK_KEYWORD_AWAIT, ITEM},
    {"\n  lambda", TOK_KEYWORD_LAMBDA, ITEM},
    {"\n  not", TOK_KEYWORD_NOT, ITEM},
    {"\n  yield", TOK_KEYWORD_YIELD, ITEM},
    {"\n  match", TOK_KEYWORD_MATCH, ITEM},
    {"\n  type", TOK_KEYWORD_TYPE, ITEM},
    {"\n  _", TOK_UNDERSCORE, ITEM},
    {"\n  returned", TOK_IDENTIFIER, ITEM},
  };
  const bool before_item[TOKEN_COUNT] = {
    [TOK_IDENTIFIER] = true,
    [TOK_CLOSE_PAREN] = true
  };
  const bool after_item[TOKEN_COUNT] = {[TOK_CLOSE_PAREN] = true};
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner open = {0};
    assert(scan(&open, "(", TOK_LINE_START, 0));
    assert(scan(&open, "(", TOK_OPEN_PAREN, 1));
    assert(scan(&open, "\n  -x", TOK_SPACE, 3));
    const char *text = cases[i].text;
    enum Token token = cases[i].token;
    enum Use use = cases[i].use;
    unsigned end = (unsigned)strlen(text);
    Scanner scanner = open;
    assert(scan_with_symbols(&scanner, text, before_item, token, end));
    scanner = open;
    assert(
      scan_with_symbols(&scanner, text, after_item, token, end) == (use == ITEM)
    );
    scanner = open;
    token = use == STATEMENT ? TOK_NEWLINE : TOK_RECOVERY;
    assert(scan_in_recovery(&scanner, text, token, 1));
  }
}

static void
a_line_end_where_the_grammar_takes_a_line_start_starts_the_next_line(void) {
  static const struct {
    const char *text;
    enum Token token;
    unsigned end;
  } cases[] = {
    {"\n    x", TOK_LINE_START, 5},
    {"\n\n  or", TOK_LINE_START, 4},
    {"\n    =", TOK_LINE_START, 5},
    {"\n# c", TOK_COMMENT_START, 2},
    {"\n", TOK_NEWLINE, 1},
  };
  const bool valid[TOKEN_COUNT] = {
    [TOK_LINE_START] = true,
    [TOK_BLOCK_NEWLINE] = true,
    [TOK_COMMENT_START] = true
  };
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner scanner = {0};
    assert(scan(&scanner, "if", TOK_LINE_START, 0));
    assert(scan_with_symbols(
      &scanner,
      cases[i].text,
      valid,
      cases[i].token,
      cases[i].end
    ));
  }
}

static void a_line_end_is_a_token_where_the_grammar_takes_no_newline(void) {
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
    {false, false, "\n\n  x", TOK_BLOCK_NEWLINE, 1},
    {false, false, "\n\nx", TOK_NEWLINE, 1},
    {false, false, "\n", TOK_NEWLINE, 1},
    {false, false, "", TOK_NEWLINE, 0},
    {true, false, "\n\n  ", TOK_NEWLINE, 4},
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
    const char *text = cases[i].text;
    assert(
      scan_with_symbols(&scanner, text, valid, cases[i].token, cases[i].end)
    );
  }
}

static void
the_end_of_a_file_ends_a_block_that_still_needs_one_kind_of_line(void) {
  static const struct {
    bool same;
    bool outer;
    bool scanned;
  } cases[] = {
    {true, false, true},
    {false, true, true},
    {true, true, false},
    {false, false, false},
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
      scan_with_symbols(&scanner, "", valid, TOK_DEDENT, 0) == cases[i].scanned
    );
  }
}

static void a_comment_in_brackets_is_followed_by_one_empty_token(void) {
  for (unsigned open = 0; open < 2; ++open) {
    Scanner scanner = {0};
    assert(scan(&scanner, "(", TOK_LINE_START, 0));
    if (open) assert(scan(&scanner, "(", TOK_OPEN_PAREN, 1));
    assert(scan(&scanner, "# a\nb", TOK_COMMENT_START, 1));
    assert(scan(&scanner, " a\nb", TOK_COMMENT_CONTENT, 2));
    assert(scan(&scanner, "\nb", TOK_COMMENT_END, 0));
    char state[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
    unsigned length =
      tree_sitter_python_external_scanner_serialize(&scanner, state);
    Scanner restored = {0};
    tree_sitter_python_external_scanner_deserialize(&restored, state, length);
    if (open) {
      assert(scan(&restored, "\n)", TOK_SPACE, 0));
      assert(scan(&restored, "\n)", TOK_CLOSE_PAREN, 2));
    } else assert(scan(&restored, "\nb", TOK_NEWLINE, 1));
  }
}

static void a_token_in_recovery_leaves_a_new_state_unless_a_word(void) {
  static const struct {
    const char *text;
    enum Token token;
    unsigned end;
    bool changes;
  } cases[] = {
    {"x", TOK_IDENTIFIER, 1, false},
    {"if", TOK_KEYWORD_IF, 2, false},
    {")", TOK_CLOSE_PAREN, 1, true},
    {"\\\nx", TOK_LINE_CONTINUATION, 2, true},
    {"\n  x", TOK_RECOVERY, 1, true},
  };
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner before = {0};
    assert(scan(&before, "(", TOK_LINE_START, 0));
    assert(scan(&before, "(", TOK_OPEN_PAREN, 1));
    Scanner after = before;
    const char *text = cases[i].text;
    assert(scan_in_recovery(&after, text, cases[i].token, cases[i].end));
    assert(same_state(&before, &after) == !cases[i].changes);
    assert(scan(&after, "x", TOK_IDENTIFIER, 1));
    assert(same_state(&before, &after));
  }
}

static void a_comment_in_recovery_has_a_state_of_its_own_to_its_end(void) {
  Scanner sound = {0};
  assert(scan(&sound, "x # a\n", TOK_LINE_START, 0));
  Scanner broken = sound;
  assert(scan(&sound, "# a\n", TOK_COMMENT_START, 1));
  assert(scan_in_recovery(&broken, "# a\n", TOK_COMMENT_START, 0));
  assert(scan_in_recovery(&broken, "# a\n", TOK_COMMENT_START, 1));
  assert(!same_state(&sound, &broken));
  Scanner *scanners[] = {&sound, &broken};
  for (unsigned i = 0; i < 2; ++i)
    assert(scan(scanners[i], " a\n", TOK_COMMENT_CONTENT, 2));
  assert(!same_state(&sound, &broken));
  for (unsigned i = 0; i < 2; ++i) {
    assert(scan(scanners[i], "\n", TOK_COMMENT_END, 0));
    assert(scan(scanners[i], "\n", TOK_NEWLINE, 1));
  }
  assert(same_state(&sound, &broken));
}

static void a_comment_can_end_the_file_only_where_its_line_can_end(void) {
  static const struct {
    const char *line;
    const char *text;
    bool takes_newline;
    bool scanned;
  } cases[] = {
    {"x", "  # a", true, true},
    {"x", "  # a", false, false},
    {"x", "  # a\n", false, true},
    {"@x", "  # a", true, false},
    {"@x", "  # a\n", true, true},
  };
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner scanner = {0};
    assert(scan(&scanner, cases[i].line, TOK_LINE_START, 0));
    const bool valid[TOKEN_COUNT] = {
      [TOK_COMMENT_START] = true,
      [TOK_NEWLINE] = cases[i].takes_newline
    };
    const char *text = cases[i].text;
    assert(
      scan_with_symbols(&scanner, text, valid, TOK_COMMENT_START, 3) ==
      cases[i].scanned
    );
  }
}

static void recovery_starts_a_line_before_comments_that_end_the_file(void) {
  static const struct {
    const char *text;
    unsigned end;
  } cases[] = {{"  # a", 2}, {"\n# a", 1}};
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner scanner = {0};
    assert(scan(&scanner, "(", TOK_LINE_START, 0));
    assert(scan(&scanner, "(", TOK_OPEN_PAREN, 1));
    assert(
      scan_in_recovery(&scanner, cases[i].text, TOK_NEWLINE, cases[i].end)
    );
    assert(scan_in_recovery(&scanner, "# a", TOK_LINE_START, 0));
    assert(scan_in_recovery(&scanner, "# a", TOK_COMMENT_START, 1));
    assert(scan(&scanner, " a", TOK_COMMENT_CONTENT, 2));
    assert(scan(&scanner, "", TOK_COMMENT_END, 0));
    assert(!scan_in_recovery(&scanner, "", TOK_LINE_START, 0));
  }
}

static void
a_statement_that_can_take_a_clause_ends_before_the_last_comments(void) {
  static const struct {
    bool clause;
    enum Token token;
    unsigned end;
  } cases[] = {
    {true, TOK_LINE_START, 0},
    {false, TOK_COMMENT_START, 1},
  };
  const bool newline_valid[TOKEN_COUNT] = {[TOK_NEWLINE] = true};
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner scanner = {0};
    assert(scan(&scanner, "a", TOK_LINE_START, 0));
    assert(scan_with_symbols(&scanner, "\n# b", newline_valid, TOK_NEWLINE, 1));
    const bool valid[TOKEN_COUNT] = {
      [TOK_LINE_START] = true,
      [TOK_CLAUSE_START] = cases[i].clause,
      [TOK_COMMENT_START] = true
    };
    assert(
      scan_with_symbols(&scanner, "# b", valid, cases[i].token, cases[i].end)
    );
  }
}

static void a_decorator_ends_with_a_line_start_where_no_code_follows(void) {
  static const struct {
    const char *text;
    enum Token token;
    unsigned end;
  } cases[] = {
    {"", TOK_LINE_START, 0},
    {"\n# b", TOK_LINE_START, 1},
    {"\nb", TOK_NEWLINE, 1},
  };
  const bool newline_valid[TOKEN_COUNT] = {[TOK_NEWLINE] = true};
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner scanners[2] = {{0}};
    assert(scan(&scanners[0], "@a", TOK_LINE_START, 0));
    assert(scan_first_line(&scanners[1], "    @a", 4));
    for (unsigned j = 0; j < 2; ++j) {
      Scanner whole = scanners[j];
      assert(scan_in_recovery(
        &scanners[j],
        cases[i].text,
        cases[i].token,
        cases[i].end
      ));
      if (!*cases[i].text)
        assert(scan_with_symbols(&whole, "", newline_valid, TOK_LINE_START, 0));
    }
  }
}

static void a_symbol_parts_the_states_of_accepted_and_rejected_words(void) {
  static const struct {
    const char *text;
    bool parts;
  } cases[] = {
    {"\n  x = 1", true},
    {"\n  x.y", true},
    {"\n  x", false},
    {"\n  x y", false},
  };
  const bool after_item[TOKEN_COUNT] = {[TOK_CLOSE_PAREN] = true};
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner before = {0};
    assert(scan(&before, "(", TOK_LINE_START, 0));
    assert(scan(&before, "(", TOK_OPEN_PAREN, 1));
    assert(scan(&before, "\n  -x", TOK_SPACE, 3));
    Scanner accepted = before;
    Scanner rejected = before;
    const char *text = cases[i].text;
    assert(scan(&accepted, text, TOK_IDENTIFIER, 4));
    assert(scan_with_symbols(&rejected, text, after_item, TOK_IDENTIFIER, 4));
    assert(same_state(&before, &rejected));
    assert(same_state(&before, &accepted) == !cases[i].parts);
    assert(scan(&accepted, ")", TOK_CLOSE_PAREN, 1));
    assert(scan(&rejected, ")", TOK_CLOSE_PAREN, 1));
    assert(same_state(&accepted, &rejected));
  }
}

static void an_arrow_is_one_token_where_the_grammar_takes_none(void) {
  static const struct {
    const char *text;
    bool scanned;
  } cases[] = {
    {"->", true},
    {"-> a", true},
    {"-", false},
    {"- >", false},
    {"-a", false},
  };
  const bool valid[TOKEN_COUNT] = {[TOK_CLOSE_PAREN] = true};
  for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
    Scanner scanner = {0};
    assert(scan(&scanner, "(", TOK_LINE_START, 0));
    assert(scan(&scanner, "(", TOK_OPEN_PAREN, 1));
    const char *text = cases[i].text;
    assert(
      scan_with_symbols(&scanner, text, valid, TOK_ARROW, 2) == cases[i].scanned
    );
  }
}

static void a_line_end_drops_open_brackets_and_fields(void) {
  for (unsigned recovery = 0; recovery < 2; ++recovery) {
    Scanner scanner = {0};
    assert(scan(&scanner, "(f'", TOK_LINE_START, 0));
    assert(scan(&scanner, "(", TOK_OPEN_PAREN, 1));
    assert(scan(&scanner, "f'", TOK_FORMAT_PREFIX, 1));
    assert(scan(&scanner, "'", TOK_STRING_OPEN, 1));
    assert(scan(&scanner, "{", TOK_FIELD_OPEN, 1));
    if (recovery) assert(scan_in_recovery(&scanner, "\nx", TOK_NEWLINE, 1));
    else assert(scan(&scanner, "\n", TOK_NEWLINE, 1));
    assert(scan(&scanner, "x", TOK_LINE_START, 0));
    assert(!scan(&scanner, "}", TOK_FIELD_CLOSE, 1));
    assert(scan_in_recovery(&scanner, "\n    y", TOK_BLOCK_NEWLINE, 1));
  }
}

static void a_closing_bracket_in_recovery_leaves_the_brackets_open(void) {
  Scanner scanner = {0};
  assert(scan(&scanner, "(", TOK_LINE_START, 0));
  assert(scan(&scanner, ")", TOK_CLOSE_PAREN, 1));
  assert(scan(&scanner, "(", TOK_OPEN_PAREN, 1));
  assert(scan_in_recovery(&scanner, "]", TOK_CLOSE_BRACKET, 1));
  assert(scan_in_recovery(&scanner, "\n    x", TOK_RECOVERY, 1));
  assert(scan(&scanner, ")", TOK_CLOSE_PAREN, 1));
  assert(scan_in_recovery(&scanner, "\n    x", TOK_BLOCK_NEWLINE, 1));
}

static void a_line_goes_on_where_the_grammar_takes_a_closing_bracket(void) {
  const bool valid[TOKEN_COUNT] = {
    [TOK_IDENTIFIER] = true,
    [TOK_CLOSE_BRACKET] = true
  };
  Scanner scanner = {0};
  assert(scan(&scanner, "x", TOK_LINE_START, 0));
  assert(scan_with_symbols(&scanner, "\n    x", valid, TOK_SPACE, 5));
  assert(scan_with_symbols(&scanner, "x", valid, TOK_IDENTIFIER, 1));
  assert(scan_in_recovery(&scanner, "\n    y", TOK_RECOVERY, 1));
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
  Scanner spaces = *scanner;
  assert(scan_stray_indentation(&spaces, "        pass", 8));
  assert(scan(scanner, "\tpass", TOK_LINE_START, 1));
  assert(scan(scanner, "", TOK_NEWLINE, 0));
  assert(scan(scanner, "", TOK_DEDENT, 0));
  assert(!scan(scanner, "", TOK_DEDENT, 0));
  tree_sitter_python_external_scanner_destroy(scanner);
}

static void
indentation_and_replacement_fields_share_the_serialized_limit(void) {
  Scanner scanner = {0};
  enum { first_depth = 4, field_depth = 286, full_depth = 288 };
  char line[full_depth + 3] = "   ";
  for (unsigned depth = first_depth; depth <= field_depth; ++depth) {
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
  unsigned length =
    tree_sitter_python_external_scanner_serialize(&scanner, state);
  assert(length == sizeof(state));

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
  const bool valid[TOKEN_COUNT] = {[TOK_INDENT] = true};
  Scanner full = restored;
  assert(scan_with_symbols(&full, line, valid, TOK_RECOVERY, full_depth + 1));
  for (unsigned depth = full_depth; depth >= first_depth; --depth)
    assert(scan(&restored, "", TOK_DEDENT, 0));
  assert(!scan(&restored, "", TOK_DEDENT, 0));
}

static void a_prefix_applies_only_to_the_quote_that_follows_it(void) {
  Scanner scanner = {0};
  enum { full_depth = 285 };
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
  assert(length == 11);
  Scanner restored = {0};
  tree_sitter_python_external_scanner_deserialize(&restored, state, length);
  Scanner tabs = restored;
  assert(scan_stray_indentation(&tabs, "\t\tpass", 2));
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
  recovery_starts_a_line_after_the_code_and_after_each_dedent();
  a_line_that_fits_no_level_starts_after_its_indentation();
  a_body_is_deeper_than_a_line_that_fits_no_level();
  a_line_after_a_broken_header_has_its_own_depth_and_kind();
  a_line_at_an_outer_level_ends_each_deeper_block_even_if_none_can_end();
  a_line_start_is_read_even_if_the_grammar_takes_none();
  empty_lines_before_a_line_are_one_token();
  a_clause_line_is_told_by_its_first_word();
  recovery_tells_a_line_end_by_the_next_line_of_code();
  recovery_joins_lines_without_code_to_the_line_before_them();
  the_first_line_end_in_brackets_is_a_token_if_the_grammar_takes_the_line();
  each_statement_has_one_line_end_token_in_its_brackets();
  a_later_line_end_in_brackets_is_read_with_the_next_token();
  the_next_line_in_brackets_starts_an_item_where_the_grammar_takes_none();
  the_first_word_tells_how_a_deeper_line_goes_on_in_brackets();
  a_line_end_where_the_grammar_takes_a_line_start_starts_the_next_line();
  a_line_end_is_a_token_where_the_grammar_takes_no_newline();
  the_end_of_a_file_ends_a_block_that_still_needs_one_kind_of_line();
  a_comment_in_brackets_is_followed_by_one_empty_token();
  a_token_in_recovery_leaves_a_new_state_unless_a_word();
  a_comment_in_recovery_has_a_state_of_its_own_to_its_end();
  a_comment_can_end_the_file_only_where_its_line_can_end();
  recovery_starts_a_line_before_comments_that_end_the_file();
  a_statement_that_can_take_a_clause_ends_before_the_last_comments();
  a_decorator_ends_with_a_line_start_where_no_code_follows();
  a_symbol_parts_the_states_of_accepted_and_rejected_words();
  an_arrow_is_one_token_where_the_grammar_takes_none();
  a_line_end_drops_open_brackets_and_fields();
  a_closing_bracket_in_recovery_leaves_the_brackets_open();
  a_line_goes_on_where_the_grammar_takes_a_closing_bracket();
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
