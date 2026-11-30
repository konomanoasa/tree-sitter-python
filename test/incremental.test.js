import assert from "node:assert/strict";
import { test } from "node:test";
import { createParser } from "./support/parser.js";

function snapshot(node) {
  return [
    node.type,
    node.startIndex,
    node.endIndex,
    node.startPosition,
    node.endPosition,
    ...node.children.map((child, index) => [
      node.fieldNameForChild(index),
      snapshot(child),
    ]),
  ];
}

function editHistory(source) {
  const parser = createParser();
  let tree = parser.parse(source);
  return (row, column, removed, inserted) => {
    const lines = source.split("\n");
    const offset =
      lines
        .slice(0, row)
        .reduce((length, line) => length + line.length + 1, 0) + column;
    assert.equal(source.slice(offset, offset + removed.length), removed);
    tree.edit({
      startIndex: offset,
      oldEndIndex: offset + removed.length,
      newEndIndex: offset + inserted.length,
      startPosition: { row, column },
      oldEndPosition: { row, column: column + removed.length },
      newEndPosition: { row, column: column + inserted.length },
    });
    source =
      source.slice(0, offset) +
      inserted +
      source.slice(offset + removed.length);
    tree = parser.parse(source, tree);
    assert.deepEqual(
      snapshot(tree.rootNode),
      snapshot(createParser().parse(source).rootNode),
    );
    return tree.rootNode;
  };
}

test("Deleting and restoring a right operand preserves its else clause and issue position", () => {
  const edit = editHistory("if ready:\n    value = 1\nelse:\n    pass\n");
  const damaged = edit(1, 11, " 1", "");
  const [issue] = damaged.descendantsOfType("syntax_issue");
  assert.deepEqual(issue.startPosition, { row: 1, column: 11 });
  assert.deepEqual(issue.startPosition, issue.endPosition);
  assert.equal(damaged.descendantsOfType("else_clause").length, 1);
  edit(1, 11, "", " 1");
});

test("Closing a grouping restores the original CRLF suite after a dedent", () => {
  const edit = editHistory("if ok:\r\n\tx = (1)\r\nelse: pass\r\n");
  edit(1, 7, ")", "");
  edit(1, 7, "", ")");
});

test("Deleting nested closers before a semicolon preserves both assignments in the inline suite", () => {
  const edit = editHistory("if ok: x = ([1]); y = 2\nelse: pass");
  const damaged = edit(0, 14, "])", "");
  const statement = damaged.firstNamedChild;
  const body = statement?.childForFieldName("body");
  assert.deepEqual(
    body?.namedChildren.map((node) => node.type),
    ["assignment", "assignment"],
  );
  assert.equal(body?.lastNamedChild?.text, "y = 2");
  assert.equal(statement?.lastNamedChild?.type, "else_clause");
  assert.deepEqual(
    damaged
      .descendantsOfType("invalid_syntax")
      .map((node) => [
        node.firstNamedChild?.type,
        node.startIndex,
        node.endIndex,
      ]),
    [
      ["missing_close_bracket", 14, 14],
      ["missing_close_paren", 14, 14],
    ],
  );
  const repaired = edit(0, 14, "", "])");
  assert.equal(repaired.hasError, false);
  assert.equal(repaired.descendantsOfType("syntax_issue").length, 0);
});

test("Deleting a closer in an inline suite retains its statement and the matching continuation clause", () => {
  for (const [line, clause, owner, following] of [
    ["if x: y = (1)", "else: pass", "if_statement", "else_clause"],
    ["try: y = (1)", "except* E: pass", "try_statement", "except_group_clause"],
    ["while x: y = (1)", "else: pass", "while_statement", "else_clause"],
  ]) {
    const edit = editHistory(`def f():\n  ${line}  # body\n  ${clause}\n`);
    const column = line.length + 1;
    const damaged = edit(1, column, ")", "");
    const [statement] = damaged.descendantsOfType(owner);
    assert.equal(statement.lastNamedChild?.type, following);
    const [issue] = statement.descendantsOfType("missing_close_paren");
    assert.deepEqual(issue.startPosition, { row: 1, column });
    assert.deepEqual(issue.endPosition, issue.startPosition);
    assert.equal(damaged.hasError, false);
    const repaired = edit(1, column, "", ")");
    assert.equal(repaired.descendantsOfType("syntax_issue").length, 0);
  }
});

test("Changing the radix reclassifies digit runs and restoring the prefix restores the octal leaves", () => {
  const edit = editHistory("mask = 0o76_3\nuse(mask)\n");
  const root = edit(0, 8, "o", "b");
  assert.deepEqual(
    root
      .descendantsOfType("invalid_base_digit")
      .map((n) => [n.startIndex, n.endIndex]),
    [
      [9, 11],
      [12, 13],
    ],
  );
  const repaired = edit(0, 8, "b", "o").descendantsOfType("integer")[0];
  assert.deepEqual(
    repaired.children.map((n) => [n.type, n.text]),
    [
      ["0o", "0o"],
      ["octal_digits", "76"],
      ["_", "_"],
      ["octal_digits", "3"],
    ],
  );
});

test("Completing an exponent at EOF restores its leaves and an adjacent J changes the owner", () => {
  const edit = editHistory("01.5E-2");
  const partial = edit(0, 6, "2", "");
  assert.equal(partial.hasError, false);
  const [missing] = partial.descendantsOfType("missing_digits");
  assert.deepEqual([missing.startIndex, missing.endIndex], [6, 6]);
  for (const [before, after, owner] of [
    ["", "2J", "imaginary"],
    ["2J", "2", "float"],
  ]) {
    const root = edit(0, 6, before, after);
    assert.equal(root.hasError, false);
    const [number] = root.descendantsOfType(owner);
    assert.equal(number.text, `01.5E-${after}`);
    assert.equal(number.firstChild?.text, "01");
    const [exp] = number.descendantsOfType("exponent_part");
    assert.deepEqual(
      exp.children.map((n) => [n.type, n.startIndex, n.endIndex]),
      [
        ["E", 4, 5],
        ["-", 5, 6],
        ["decimal_digits", 6, 7],
      ],
    );
    if (owner === "imaginary") assert.equal(number.lastChild?.type, "J");
  }
});

test("Trailing field whitespace stays inside a missing brace at EOF and before the outer quote", () => {
  const edit = editHistory("t'{v:{w  }}'");
  const truncated = edit(0, 9, "}}'", "");
  assert.equal(truncated.descendantsOfType("format_text").length, 0);
  assert.deepEqual(
    truncated
      .descendantsOfType("missing_field_close")
      .map((node) => node.startIndex),
    [9, 9],
  );
  const quoted = edit(0, 9, "", "'");
  assert.equal(quoted.descendantsOfType("string_content").length, 0);
  assert.equal(quoted.descendantsOfType("format_text").length, 0);
  assert.deepEqual(
    quoted.descendantsOfType("invalid_syntax").map((node) => node.startIndex),
    [9, 9],
  );
  const restored = edit(0, 9, "", "}}");
  assert.equal(restored.descendantsOfType("syntax_issue").length, 0);
});

test("Removing and restoring a nested format field brace preserves the outer string", () => {
  const source = 'f"{value:{width}}"';
  const index = source.lastIndexOf("}");
  const edit = editHistory(source);
  assert.equal(
    edit(0, index, "}", "").descendantsOfType("missing_field_close").length,
    1,
  );
  edit(0, index, "", "}");
});

test("Indenting an else suite reassigns it from the outer to the inner conditional", () => {
  const edit = editHistory("if a:\n    if b: pass\nelse: pass\n");
  edit(2, 0, "", "    ");
  edit(2, 0, "    ", "");
});

test("Removing an explicit line join produces a local missing operand and repairing it joins the expression", () => {
  const edit = editHistory(["x = a + \\", "b", ""].join("\n"));
  assert.equal(
    edit(0, 8, "\\", "").descendantsOfType("missing_operand").length,
    1,
  );
  edit(0, 8, "", "\\");
});

test("Editing the end of an explicitly continued assignment keeps the missing value at the equals sign", () => {
  const edit = editHistory("x = \\\r\n  1");
  for (const [removed, inserted, outcome] of [
    ["1", "", "incomplete_syntax"],
    ["", "# end", "invalid_syntax"],
  ]) {
    const root = edit(1, 2, removed, inserted);
    const [reason] = root.descendantsOfType("missing_assignment_value");
    assert.equal(reason.parent?.type, outcome);
    assert.deepEqual([reason.startIndex, reason.endIndex], [3, 3]);
    assert.equal(root.descendantsOfType("line_continuation")[0].text, "\\\r\n");
  }
  const repaired = edit(1, 2, "# end", "1");
  assert.equal(repaired.descendantsOfType("syntax_issue").length, 0);
});

test("Changing a continued comment to a statement rechecks indentation before the first backslash", () => {
  const edit = editHistory(
    [
      "if ok:",
      "    start()",
      "\\",
      "    \\",
      "    # pass",
      "finish()",
      "",
    ].join("\r\n"),
  );
  const root = edit(4, 4, "# ", "");
  const pass = root.namedChildren.find(
    (node) => node.type === "pass_statement",
  );
  assert.deepEqual(pass?.startPosition, { row: 4, column: 4 });
  assert.deepEqual(pass.endPosition, { row: 4, column: 8 });
  edit(4, 4, "", "# ");
});

test("Editing a conversion and its surrounding grouping keeps both issues and the following clause in order", () => {
  const line = "    x = (f'{value!r}')";
  const edit = editHistory(`if ok:\n${line}\nelse: pass\n`);
  const name = line.indexOf("!r") + 1;
  const close = line.lastIndexOf(")");
  edit(1, name, "r", "repr");
  const root = edit(1, close + 3, ")", "");
  assert.deepEqual(
    root
      .descendantsOfType([
        "invalid_conversion",
        "missing_close_paren",
        "else_clause",
      ])
      .map((n) => n.type),
    ["invalid_conversion", "missing_close_paren", "else_clause"],
  );
  edit(1, name, "repr", "r");
  edit(1, close, "", ")");
});

test("Replacing, deleting and restoring a conversion name changes only its diagnostic", () => {
  const edit = editHistory("f'{x!r:3}'");
  for (const [before, after, reason] of [
    ["r", "1", "invalid_conversion"],
    ["1", "", "missing_conversion_name"],
    ["", "r", ""],
  ]) {
    const root = edit(0, 5, before, after);
    assert.equal(root.hasError, false);
    const [field] = root.descendantsOfType("replacement_field");
    assert.equal(field.childForFieldName("value")?.text, "x");
    assert.equal(field.lastChild?.text, "}");
    assert.equal(field.descendantsOfType("format_spec")[0]?.text, ":3");
    const [conversion] = field.descendantsOfType("conversion");
    assert.equal(conversion.firstChild?.text, "!");
    const issue = conversion.childForFieldName("issue");
    if (reason) {
      assert.ok(issue);
      assert.equal(issue.firstNamedChild?.type, "invalid_syntax");
      assert.equal(issue.firstNamedChild.firstNamedChild?.type, reason);
      assert.deepEqual(
        [issue.startIndex, issue.endIndex],
        [5, 5 + after.length],
      );
    } else {
      assert.equal(root.descendantsOfType("syntax_issue").length, 0);
      assert.equal(conversion.childForFieldName("name")?.text, "r");
    }
  }
  const comparison = edit(0, 5, "r", "=1");
  const [field] = comparison.descendantsOfType("replacement_field");
  assert.equal(field.childForFieldName("value")?.type, "comparison");
  assert.equal(field.descendantsOfType("conversion").length, 0);
  assert.equal(field.descendantsOfType("format_spec")[0]?.text, ":3");
});

test("Editing the first conversion token moves the diagnostic to exactly the invalid tokens", () => {
  const edit = editHistory("f'{x!r:3}'");
  for (const [before, after, name, invalid, start] of [
    ["r", "1+2", "", "1+2", 5],
    ["1+2", "r+2", "r", "+2", 6],
    ["r+2", "repr + 2 ", "", "repr + 2", 5],
    ["repr + 2 ", "a  + 2 ", "a", "+ 2", 8],
  ]) {
    const root = edit(0, 5, before, after);
    assert.equal(root.hasError, false);
    const [field] = root.descendantsOfType("replacement_field");
    assert.equal(field.childForFieldName("value")?.text, "x");
    assert.equal(field.descendantsOfType("format_spec")[0]?.text, ":3");
    const [conversion] = field.descendantsOfType("conversion");
    assert.equal(conversion.childForFieldName("name")?.text ?? "", name);
    assert.equal(root.descendantsOfType("syntax_issue").length, 1);
    const issue = conversion.childForFieldName("issue");
    assert.ok(issue);
    assert.equal(
      issue.firstNamedChild?.firstNamedChild?.type,
      "invalid_conversion",
    );
    assert.equal(issue.text, invalid);
    assert.equal(issue.startIndex, start);
    assert.equal(issue.endIndex, issue.startIndex + issue.text.length);
  }
});

test("Repairing a bracket moves the format colon past the whole invalid conversion suffix", () => {
  const slices = "+v[1:2]".repeat(16);
  const prefix = `+'a:b'${slices}+v[1`;
  const source = `f'{x!r${prefix}:2]:3}'`;
  const close = source.lastIndexOf("]");
  const edit = editHistory(source);
  for (const [removed, inserted, suffix, format] of [
    ["]", "", prefix, ":2:3"],
    ["", "]", `${prefix}:2]`, ":3"],
  ]) {
    const root = edit(0, close, removed, inserted);
    assert.equal(root.hasError, false);
    const [field] = root.descendantsOfType("replacement_field");
    const [conversion] = field.descendantsOfType("conversion");
    assert.equal(conversion.childForFieldName("name")?.text, "r");
    const [reason] = conversion.descendantsOfType("invalid_conversion");
    assert.equal(reason.text, suffix);
    assert.equal(reason.descendantsOfType("string_literal")[0]?.text, "'a:b'");
    assert.equal(field.descendantsOfType("format_spec")[0]?.text, format);
    assert.equal(field.lastChild?.text, "}");
  }
});

test("A nested quoted expression stays with the slice or format when its closing bracket moves", () => {
  const literal = `f"{values['q']}"`;
  const source = `f'{x!r+[0:${literal}]:3}'`;
  const close = source.lastIndexOf("]");
  const edit = editHistory(source);
  for (const [removed, inserted, invalid, format] of [
    ["]", "", "+[0", `:${literal}:3`],
    ["", "]", `+[0:${literal}]`, ":3"],
  ]) {
    const root = edit(0, close, removed, inserted);
    assert.equal(root.hasError, false);
    const [field] = root.descendantsOfType("replacement_field");
    assert.equal(
      field.descendantsOfType("invalid_conversion")[0]?.text,
      invalid,
    );
    assert.equal(field.descendantsOfType("format_spec")[0]?.text, format);
    assert.equal(field.lastChild?.text, "}");
  }
});

test("Completing a quoted conversion at EOF rechecks the preceding raw prefix", () => {
  const source = "f'{x!r'";
  const edit = editHistory(source);
  const tail = "a:b':3}'";
  const completed = edit(0, source.length, "", tail);
  assert.equal(completed.hasError, false);
  assert.equal(
    completed.descendantsOfType("invalid_conversion")[0]?.text,
    "r'a:b'",
  );
  assert.equal(completed.descendantsOfType("format_spec")[0]?.text, ":3");
  const restored = edit(0, source.length, tail, "");
  assert.equal(restored.hasError, false);
  assert.equal(restored.descendantsOfType("conversion_name")[0]?.text, "r");
  assert.equal(
    restored.descendantsOfType("missing_field_close")[0]?.startIndex,
    6,
  );
  assert.equal(restored.descendantsOfType("string_close")[0]?.startIndex, 6);
  const operator = edit(0, source.length, "", " + f'{y:3}'");
  const [sum] = operator.descendantsOfType("binary_expression");
  assert.equal(sum.childForFieldName("left")?.text, source);
  assert.equal(sum.childForFieldName("right")?.text, "f'{y:3}'");
});

test("A digit separator can be completed after a fractional digit but cannot start the fraction", () => {
  const edit = editHistory("0.5_");
  const misplaced = edit(0, 2, "5", "");
  assert.equal(misplaced.hasError, true);
  assert.equal(misplaced.descendantsOfType("missing_digits").length, 0);
  const partial = edit(0, 2, "", "5");
  assert.equal(partial.descendantsOfType("incomplete_syntax").length, 1);
  assert.equal(partial.descendantsOfType("missing_digits")[0].startIndex, 4);
  const complete = edit(0, 4, "", "1");
  assert.equal(complete.descendantsOfType("float")[0].text, "0.5_1");
});

test("Repairing an interpolation delimiter preserves its conversion, format or slice", () => {
  for (const [source, delimiter, reason, suffix] of [
    ["f'{(x)!r}'", ")", "missing_close_paren", "conversion"],
    ["t'{[x]:>3}'", "]", "missing_close_bracket", "format_spec"],
    ["f'{items[1:3]!a}'", "]", "missing_close_bracket", "slice"],
  ]) {
    const edit = editHistory(source);
    const column = source.indexOf(delimiter);
    const damaged = edit(0, column, delimiter, "");
    assert.equal(damaged.hasError, false);
    assert.equal(damaged.descendantsOfType(reason)[0].startIndex, column);
    assert.equal(damaged.descendantsOfType(suffix).length, 1);
    const repaired = edit(0, column, "", delimiter);
    assert.equal(repaired.descendantsOfType("syntax_issue").length, 0);
  }
});

test("Typing a Unicode name at EOF preserves each real leaf and the extent of the escape issue", () => {
  const edit = editHistory("'");
  let column = 1;
  for (const { inserted, parts, outcome } of [
    { inserted: "\\N", parts: ["\\N"], outcome: "incomplete_syntax" },
    { inserted: "{", parts: ["\\N", "{"], outcome: "incomplete_syntax" },
    {
      inserted: "SPACE",
      parts: ["\\N", "{", "SPACE"],
      outcome: "incomplete_syntax",
    },
    { inserted: "'", parts: ["\\N", "{", "SPACE"], outcome: "invalid_syntax" },
  ]) {
    const root = edit(0, column, "", inserted);
    column += inserted.length;
    const [literal] = root.descendantsOfType("string_literal");
    const [issue] = literal.childrenForFieldName("issue");
    const [reason] = issue.descendantsOfType("invalid_escape");
    const [named] = reason.namedChildren;
    assert.equal(issue.firstNamedChild?.type, outcome);
    assert.equal(named.type, "named_unicode_escape");
    assert.deepEqual(
      named.children.map((child) => child.text),
      parts,
    );
    assert.deepEqual(
      [issue.startIndex, issue.endIndex],
      [1, 1 + parts.join("").length],
    );
  }
  const complete = edit(0, 9, "", "}");
  assert.equal(complete.descendantsOfType("syntax_issue").length, 0);
  const [named] = complete.descendantsOfType("named_unicode_escape");
  assert.deepEqual(
    named.children.map((child) => child.type),
    ["\\N", "{", "unicode_name", "}"],
  );
  assert.equal(named.childForFieldName("name")?.text, "SPACE");
  const empty = edit(0, 4, "SPACE", "").descendantsOfType("invalid_escape")[0];
  assert.equal(empty.text, "\\N{}");
  assert.equal(empty.parent?.type, "invalid_syntax");
  assert.deepEqual(
    empty.namedChildren[0].children.map((child) => child.text),
    ["\\N", "{", "}"],
  );
});

test("Editing a literal prefix switches between Unicode names, raw fields and bytes escapes", () => {
  const edit = editHistory("f'\\N{SPACE}{x}'");
  let previous = "f";
  for (const { prefix, names, values, escapes } of [
    { prefix: "rf", names: [], values: ["SPACE", "x"], escapes: [] },
    { prefix: "b", names: [], values: [], escapes: ["\\N"] },
    { prefix: "r", names: [], values: [], escapes: [] },
    { prefix: "t", names: ["SPACE"], values: ["x"], escapes: [] },
  ]) {
    const root = edit(0, 0, previous, prefix);
    previous = prefix;
    assert.equal(root.hasError, false);
    assert.equal(root.descendantsOfType("syntax_issue").length, 0);
    assert.deepEqual(
      root.descendantsOfType("unicode_name").map((node) => node.text),
      names,
    );
    assert.deepEqual(
      root
        .descendantsOfType("replacement_field")
        .map((node) => node.childForFieldName("value")?.text),
      values,
    );
    assert.deepEqual(
      root.descendantsOfType("escape_sequence").map((node) => node.text),
      escapes,
    );
  }
});

test("Deleting and restoring a closer before a sibling case preserves both clauses", () => {
  const edit = editHistory(
    "match x:\n    case 1:\n        y=(1)\n    case 2: pass\n",
  );
  const damaged = edit(2, 12, ")", "");
  const match = damaged.firstNamedChild;
  assert.ok(match);
  assert.equal(match.type, "match_statement");
  const cases = match.namedChildren.filter(
    (node) => node.type === "case_clause",
  );
  assert.deepEqual(
    cases.map((node) => node.childForFieldName("pattern")?.text),
    ["1", "2"],
  );
  const assignment = cases[0].childForFieldName("body")?.firstNamedChild;
  assert.ok(assignment);
  assert.equal(assignment.childForFieldName("target")?.text, "y");
  const issue = assignment
    .childForFieldName("value")
    ?.childForFieldName("issue");
  assert.ok(issue);
  assert.equal(
    issue.toString(),
    "(syntax_issue (invalid_syntax (missing_close_paren)))",
  );
  assert.deepEqual(issue.startPosition, { row: 2, column: 12 });
  assert.deepEqual(issue.endPosition, issue.startPosition);
  assert.equal(
    cases[1].childForFieldName("body")?.firstNamedChild?.type,
    "pass_statement",
  );
  assert.equal(damaged.hasError, false);
  const repaired = edit(2, 12, "", ")");
  assert.equal(repaired.hasError, false);
  assert.equal(repaired.descendantsOfType("case_clause").length, 2);
  assert.equal(repaired.descendantsOfType("syntax_issue").length, 0);
});

test("A case subscript at the match margin switches between a dictionary key and a sibling pattern", () => {
  const edit = editHistory(
    "match x:\n    case _:\n        d = {\n    case[0]: value}\n",
  );
  const damaged = edit(3, 18, "}", "");
  assert.equal(damaged.hasError, false);
  assert.equal(damaged.descendantsOfType("case_clause").length, 2);
  assert.equal(damaged.descendantsOfType("sequence_pattern")[0].text, "[0]");
  const reason = damaged.descendantsOfType("missing_close_brace")[0];
  assert.deepEqual(reason.startPosition, { row: 2, column: 13 });
  assert.deepEqual(reason.endPosition, reason.startPosition);
  const repaired = edit(3, 18, "", "}");
  assert.equal(repaired.hasError, false);
  assert.equal(repaired.descendantsOfType("syntax_issue").length, 0);
  assert.equal(repaired.descendantsOfType("case_clause").length, 1);
  const pair = repaired.descendantsOfType("dictionary_pair")[0];
  assert.deepEqual(pair.startPosition, { row: 3, column: 4 });
  assert.equal(
    pair.childForFieldName("key")?.childForFieldName("object")?.text,
    "case",
  );
  assert.equal(pair.childForFieldName("value")?.text, "value");
});

test("Editing the colon or indentation of a sibling case rechecks the earlier missing closer", () => {
  const edit = editHistory(
    "match x:\n    case 1: y=(1\n    case 'a:b': pass\n",
  );
  const boundary = { row: 1, column: 16 };
  for (const [column, removed, inserted] of [
    [14, ":", ""],
    [0, "    ", "        "],
  ]) {
    const changed = edit(2, column, removed, inserted);
    const premature = changed
      .descendantsOfType("missing_close_paren")
      .filter(
        (node) =>
          node.startPosition.row === boundary.row &&
          node.startPosition.column === boundary.column,
      );
    assert.equal(premature.length, 0);
    const restored = edit(2, column, inserted, removed);
    assert.equal(restored.hasError, false);
    assert.equal(restored.descendantsOfType("case_clause").length, 2);
    assert.deepEqual(
      restored.descendantsOfType("missing_close_paren")[0].startPosition,
      boundary,
    );
  }
});

test("Only the excess indentation of a case belongs to its match", () => {
  const edit = editHistory("match v:\n    case 1: pass\n    case 2: pass\n");
  const damaged = edit(2, 4, "", "  ");
  const [issue] = damaged.descendantsOfType("syntax_issue");
  assert.equal(issue.parent?.type, "match_statement");
  assert.deepEqual(issue.startPosition, { row: 2, column: 4 });
  assert.deepEqual(issue.endPosition, { row: 2, column: 6 });
  assert.equal(damaged.descendantsOfType("case_clause").length, 2);
  const repaired = edit(2, 4, "  ", "");
  assert.equal(repaired.descendantsOfType("syntax_issue").length, 0);
});

test("Changing the spelling or qualification of the future module rechecks the lazy keyword", () => {
  const module = "__ｆｕｔｕｒｅ__";
  const edit = editHistory(`lazy from .${module} import annotations\n`);
  const absolute = edit(0, 10, ".", "");
  function checkFuture(root, spelling) {
    assert.equal(root.hasError, false);
    const statement = root.firstNamedChild;
    const name = statement.childForFieldName("module").firstNamedChild;
    assert.equal(name.type, "identifier");
    assert.deepEqual(
      [name.text, name.startIndex, name.endIndex],
      [spelling, 10, 10 + spelling.length],
    );
    const reason =
      statement.childForFieldName("issue").firstNamedChild.firstNamedChild;
    assert.equal(reason.type, "invalid_lazy_import");
    assert.deepEqual(
      [reason.startIndex, reason.endIndex, reason.text],
      [0, 4, "lazy"],
    );
    assert.equal(reason.firstChild?.type, "lazy");
  }
  checkFuture(absolute, module);
  checkFuture(edit(0, 12, "ｆ", "𝒇"), "__𝒇ｕｔｕｒｅ__");
  const upper = edit(0, 12, "𝒇", "Ｆ");
  assert.equal(upper.descendantsOfType("syntax_issue").length, 0);
  checkFuture(edit(0, 12, "Ｆ", "ｆ"), module);
  const qualified = edit(0, 10 + module.length, "", ".tools");
  assert.equal(qualified.descendantsOfType("syntax_issue").length, 0);
  checkFuture(edit(0, 10 + module.length, ".tools", ""), module);
  const relative = edit(0, 10, "", ".");
  assert.equal(relative.descendantsOfType("syntax_issue").length, 0);
});

test("A stray closing delimiter before a nested if condition retains the condition after an edit", () => {
  const edit = editHistory("if x:\r\n\tif y:\r\n\t\tv=(k)\r\nelif z: pass\r\n");
  const damaged = edit(1, 4, "", ")");
  const nested = damaged.descendantsOfType("if_statement")[1];
  assert.equal(nested.childForFieldName("condition")?.text, "y");
  assert.equal(nested.descendantsOfType("missing_condition").length, 0);
  edit(1, 4, ")", "");
});

test("A tab-dependent dedent keeps its diagnostic after popping the suite", () => {
  const spaces = "         ";
  const edit = editHistory(`if a:\n${spaces}pass\n${spaces}pass\n`);
  const damaged = edit(2, 0, spaces, "\t");
  const [issue] = damaged.descendantsOfType("syntax_issue");
  assert.equal(issue.parent?.type, "file");
  assert.equal(issue.descendantsOfType("ambiguous_indentation").length, 1);
  assert.equal(issue.text, "\t");
  const repaired = edit(2, 0, "\t", spaces);
  assert.equal(repaired.descendantsOfType("syntax_issue").length, 0);
});
