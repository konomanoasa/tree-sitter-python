import assert from "node:assert/strict";
import { test } from "node:test";
import { snapshot } from "./support/cst.js";
import { createParser, editSource } from "./support/parser.js";

function editHistory(source, options = {}) {
  const parser = createParser();
  let tree = parser.parse(source, null, options);
  return (row, column, removed, inserted, expectRecovery = false) => {
    source = editSource(tree, source, row, column, removed, inserted);
    tree = parser.parse(source, tree, options);
    const fresh = createParser().parse(source).rootNode;
    assert.equal(fresh.hasError, expectRecovery, source);
    assert.equal(tree.rootNode.hasError, expectRecovery, source);
    if (expectRecovery) {
      assert.deepEqual(
        snapshot(createParser().parse(source).rootNode),
        snapshot(fresh),
      );
    } else {
      assert.deepEqual(snapshot(tree.rootNode), snapshot(fresh));
    }
    return tree.rootNode;
  };
}

function repair(prefix, intact, damaged, suffix = "") {
  const edit = editHistory(prefix + intact + suffix);
  const lines = prefix.split("\n");
  const row = lines.length - 1;
  const column = lines[row].length;
  edit(row, column, intact, damaged, true);
  const restored = edit(row, column, damaged, intact);
  assert.equal(restored.hasError, false, prefix + intact + suffix);
  return restored;
}

test("Repairing primary expressions restores operands, arguments and dictionary entries", () => {
  for (const [prefix, intact, damaged, suffix] of [
    ["result = await ", "", "*", "fn(*xs) + tail"],
    ["await ", "obj", "*obj"],
    ["await ", "(~a)", "*~a"],
    ["await", " a", "***a"],
    ["await ", "f(a, b)", "*a b"],
    ["x = a ", "in xs", "i"],
    ["await table[", ":", "", "]"],
    ["await {key:", " value", "", "}"],
    ["[a + ", "b", "", ", c]"],
    ["not ", "ready", ""],
    ["data = ", "42", ""],
  ])
    repair(prefix, intact, damaged, suffix);
});

test("Unpacking edits restore lists, comparisons and legal assignment targets", () => {
  for (const [prefix, intact, damaged, suffix] of [
    ["", "a, b", "1", " = values"],
    ["head = ", "x", "(x + y)", " = values"],
    ["[a, ", "b", "(*b)", ", *c] = values"],
    ["*a, b + c ", "==", "=", " 1"],
    ["", "a", "*a", " += b"],
    ["return *items", ",", ""],
    ["yield *xs", ",", ""],
    ["for x in *xs", ",", "", ": pass"],
    ["[x for ", "[*s]", "*s", " in xs]"],
    ["with resource as ", "[*parts]", "*parts", ": pass"],
    ["f'{*a", ",", "", "}'"],
    ["[*a", ",", " ", "b]"],
    ["f(*a", ",", " ", "b)"],
    ["[*a, ", "item", "as", "]"],
    ["(*xs, ", "y", "*", ")"],
    ["[*a ", "for", "fo", " x in xs]"],
    ["del ", "a", "*a"],
  ])
    repair(prefix, intact, damaged, suffix);
});

test("Repairing pattern items restores their capture names and nesting", () => {
  for (const [prefix, intact, damaged, suffix] of [
    ["match val:\n    case C() as ", "name", "_", ": pass"],
    ["match val:\n    case C() as ", "name", "", " if ready: pass"],
    ["match val:\n    case C(", "x=value", "**value", "): pass"],
    ["match val:\n    case C(", "a", "*a", "): pass"],
    ["match val:\n    case ", "{**rest}", "[**rest]", ": pass"],
    ["match val:\n    case [*first, ", "[*rest]", "(*rest)", "]: pass"],
  ])
    repair(prefix, intact, damaged, suffix);
});

test("Closing expressions restores neighboring clauses and replacement fields", () => {
  for (const [prefix, intact, damaged, suffix] of [
    ["if a: x=(g(y", "))", "", "; z=2\nelse: pass"],
    ["if x:\r\n    y=(z", ")", "", "\r\nelse: pass"],
    ["match x:\n    case 1: y=(1", ")", "", "\n    case 'a:b': pass"],
    [
      "match x:\n    case _:\n        d={\n    case[0]: 2",
      "}",
      " # comment\r\n",
    ],
    ["f'{(a", ")", "", "=}'"],
    ["t'{[x", "]", "", ":>3}'"],
    ["f'{items[1:3", "]", "", "!a}'"],
    ["f'{g(a= # argument\n ", "1)", "", "}'"],
    ["x = \\\r\n  ", "1", "# end"],
  ])
    repair(prefix, intact, damaged, suffix);
});

test("A sequence of edits across CR-delimited suites can be repaired", () => {
  const source = "return\rwhile b:\r  s = '''a\rb'''\r  a: int = 3\r  pass";
  const edit = editHistory(source);
  edit(0, 14, ":\r", ":", true);
  edit(0, 30, "\r  a", ":", true);
  edit(0, 29, "", " ", true);
  edit(0, 31, ":", "\n", true);
  edit(0, 17, "s ", ":", true);
  edit(0, 17, ":", "s ", true);
  edit(0, 31, "\n", ":", true);
  edit(0, 29, " ", "", true);
  edit(0, 30, ":", "\r  a", true);
  assert.equal(edit(0, 14, ":", ":\r").hasError, false);
});

test("An edit at the start of a top-level line reads only the lines around it again", () => {
  const lines = Array.from({ length: 100 }, (_, row) => `x${row} = a\n`);
  const source = lines.join("");
  for (const [removed, inserted, expected] of [
    ["", "y = b\n", [49, 50, 51]],
    ["", "# c\n", [49, 50, 51]],
    ["", "\n", [49, 50, 51]],
    ["x50", "y", [49, 50]],
    [lines[50], "", [49, 50]],
  ]) {
    const parser = createParser();
    const tree = parser.parse(source);
    const edited = editSource(tree, source, 50, 0, removed, inserted);
    const rows = new Set();
    parser.parse((index) => {
      const end = edited.indexOf("\n", index) + 1;
      if (end) rows.add(edited.slice(0, index).split("\n").length - 1);
      return edited.slice(index, end || undefined);
    }, tree);
    assert.deepEqual([...rows], expected, JSON.stringify([removed, inserted]));
  }
});

test("Moving the header colon distinguishes a walrus condition from a damaged suite", () => {
  for (const header of ["if b", "while b", "if a: pass\nelif b"]) {
    const edit = editHistory(`${header}:  s = 1`);
    const lines = header.split("\n");
    const row = lines.length - 1;
    const end = lines[row].length;
    edit(row, end + 3, "s ", ":", true);
    const valid = edit(row, end, ":  := 1", " := 1: pass");
    assert.equal(valid.hasError, false);
    assert.equal(
      valid.descendantsOfType("assignment_expression")[0]?.text,
      "b := 1",
    );
  }
});

test("Repairing a surrogate pair in a template string restores its source range", () => {
  repair('t"}}\ud83d', "\ude00", "x", '"');
});

test("Joining and separating a keyword and a split UTF-16 pair updates the word boundary", () => {
  const options = { bufferSize: 2 };
  const conjunction = editHistory("x = a and 𝐱", options);
  conjunction(0, 9, " ", "", true);
  conjunction(0, 9, "", " ");

  const comparison = editHistory("x = a is not 𝐱", options);
  for (const [remove, insert, right] of [
    [" ", "", "not𝐱"],
    ["", " ", "𝐱"],
  ]) {
    const root = comparison(0, 12, remove, insert);
    const [owner] = root.descendantsOfType("comparison");
    assert.equal(owner.childForFieldName("right")?.text, right);
  }
});

test("Changing the low surrogate after a word extends the word", () => {
  for (const [prefix, word, suffix] of [
    ["", "a", " = 1"],
    ["x = ", "None", ""],
    ["", "f", "()"],
  ]) {
    const edit = editHistory(`${prefix}${word}\u{1d455}${suffix}`);
    const column = prefix.length + word.length + 1;
    const root = edit(0, column, "\udc55", "\udc56");
    const identifier = root.descendantsOfType("identifier").at(-1);
    assert.equal(identifier?.text, `${word}\u{1d456}`);
  }
});

test("Only the exceptions of a clause keep the type field when a stopped parse resumes", () => {
  const parser = createParser();
  let accepted = false;
  parser.setLogger((event) => {
    if (event === "accept") accepted = true;
  });
  const progressCallback = () => accepted;
  for (const [keyword, clause] of [
    ["except", "except_clause"],
    ["except*", "except_group_clause"],
  ]) {
    let stops = 0;
    for (let count = 2; count <= 60; count++) {
      const exceptions = Array(count).fill("E").join(", ");
      const source = `try: f()\n${keyword} ${exceptions}: g()\n`;
      accepted = false;
      if (parser.parse(source, null, { progressCallback })) continue;
      stops++;
      const [handler] = parser.parse(source).rootNode.descendantsOfType(clause);
      assert.deepEqual(
        handler.childrenForFieldName("type").map(({ type }) => type),
        Array(count).fill("identifier"),
        source,
      );
    }
    assert.ok(stops > 0, keyword);
  }
});

test("Restoring a deleted attribute name restores its fields and dot", () => {
  const edit = editHistory("a.b");
  edit(0, 2, "b", "", true);
  const root = edit(0, 2, "", "b");
  assert.equal(root.hasError, false);
  const [attribute] = root.descendantsOfType("attribute");
  assert.equal(attribute.childForFieldName("object")?.text, "a");
  assert.equal(attribute.child(1)?.text, ".");
  assert.equal(attribute.childForFieldName("name")?.text, "b");
});

test("Repairing statement headers restores the condition, target, annotation and suite", () => {
  for (const [prefix, intact, damaged, suffix] of [
    ["match x:\n    case C() ", "if x", "i", ": pass"],
    ["for ", "i in xs: pass", "i"],
    ["for x ", "in xs", "i", ": pass"],
    ["async with (c, a) ", "not in xs", "not i", ": pass"],
    ["with (c, a) ", "as pair", "a", ": pass"],
    ["with (c, a) ", "if ok else other: pass", "if"],
    ["with x ", "as item: pass", "aé"],
    ["for i ", "in", "x", " c: pass"],
    ["with x as ", "name", "", ": pass"],
    ["def f() ", "-> int: pass", "-"],
    ["def f() ", "-> int: pass", "-> "],
    ["class ", "C", "", ":\n    pass\n"],
    ["value:", " T", " # pending", "\nnext_value = 1"],
    ["match [x]:\n    ", "case _: pass", "cas"],
    ["match x:\n    case a:\n        ", "case[0]: T", "case[0]:"],
    [
      "match x:\n    case a:\n        match(x)",
      ":",
      "",
      "\n            case b: pass",
    ],
    ["if a:\n    b = 1\nelif ", "c:\n    d = 1\n", "  # d"],
    ["if a:\n         pass\n", "         ", "\t", "pass"],
    ["if a:\r\n\tif ", "y", ")y", ":\r\n\t\tv=(k)\r\nelif z: pass"],
  ])
    repair(prefix, intact, damaged, suffix);
});

test("A suffix after a parenthesized with item list changes its owner", () => {
  for (const [list, names, type] of [
    ["(a, b)", ["a", "b"], "tuple"],
    ["(a)", ["a"], "parenthesized_expression"],
  ]) {
    const edit = editHistory(`with ${list}: pass`);
    const column = "with ".length + list.length;
    const values = (root) =>
      root
        .descendantsOfType("with_item")
        .map((item) => item.childForFieldName("value"));
    assert.deepEqual(
      values(edit(0, column, "", " as pair")).map((value) => value?.type),
      [type],
    );
    assert.deepEqual(
      values(edit(0, column, " as pair", "")).map((value) => value?.text),
      names,
    );
  }
});

test("The next line tells whether closed brackets hold a target or a value", () => {
  for (const [source, row, column, removed] of [
    ["del ([a]\nif, b)", 1, 0, "if"],
    ["del ([a] # b\nif, c)", 1, 0, "if"],
    ["[x for (a, b) # c\n[0] in d]", 1, 0, "[0]"],
    ["((a, b) # c\n\n.d) = e", 2, 0, ".d"],
  ])
    editHistory(source)(row, column, removed, "");
});

test("Editing around three unchanged dots switches between a relative import and an ellipsis", () => {
  const edit = editHistory("from ... import x");
  edit(0, 8, " import x", "", true);
  edit(0, 0, "from ", "");
  edit(0, 0, "", "from ", true);
  edit(0, 8, "", " import x");
});

test("Editing lazy imports preserves suite boundaries and leaves future features disabled", () => {
  for (const prefix of [
    "try:\n    ",
    "try:\n    if ready: ",
    "try: pass\nexcept E: ",
    "try: pass\nexcept* E: ",
    "try: pass\nexcept: ",
    "try: pass\nexcept: pass\nelse: ",
    "try: pass\nfinally: ",
  ]) {
    const suffix = prefix.startsWith("try:\n") ? "finally: pass\n" : "";
    const edit = editHistory(`${prefix}import m\n${suffix}`);
    const lines = prefix.split("\n");
    const row = lines.length - 1;
    const column = lines[row].length;
    const root = edit(row, column, "", "lazy ");
    const [statement] = root.descendantsOfType("import_statement");
    assert.equal(statement.firstChild?.type, "lazy");
    edit(row, column, "lazy ", "");
  }
  const edit = editHistory(
    "lazy from .__future__ import barry_as_FLUFL\nx != y",
  );
  edit(0, 10, ".", "");
  edit(0, 10, "__future__", "__ｆｕｔｕｒｅ__");
  edit(0, 0, "lazy ", "", true);
  edit(1, 2, "!=", "<>");
  repair("lazy from m import ", "name", "*");
});

test("Restoring number components and boundaries reclassifies bases, exponents, imaginary units and adjacent keywords", () => {
  for (const [prefix, intact, damaged, suffix] of [
    ["0", " ", "", "or x"],
    ["with 1", " ", "", "as x: pass"],
    ["a if 0_2", "", " ", "else b"],
    ["0", "o", "b", "7_1"],
    ["value=0", "X", "", "_FA_CE"],
    ["value=0b", "10", "2"],
    ["0.5_", "1", ""],
    ["0.", "5_1", "_1"],
    ["2e+", "4", ""],
    ["1.e", "5", ""],
    ["0.E", "+5", "+x"],
    ["1.e1", "0", "_"],
    ["1 if 0.5", "else", "els", " 2"],
  ])
    repair(prefix, intact, damaged, suffix);
  const edit = editHistory("1.25e-2");
  assert.equal(
    edit(0, 7, "", "J").descendantsOfType("imaginary")[0]?.text,
    "1.25e-2J",
  );
  assert.equal(
    edit(0, 7, "J", "").descendantsOfType("float")[0]?.text,
    "1.25e-2",
  );
});

test("Repairing literal boundaries restores strings, named escapes and nested format fields", () => {
  for (const [prefix, intact, damaged, suffix] of [
    ["f'{x:{w", "}}'", "   "],
    ["t'{x:{w", "}}'", "  '"],
    ['f"{x:{w', "}", "", '}"'],
    ["f'{x!", "r", " r", ":>{width}}'"],
    ["f'{x!", "s", "0", "}'"],
    ["t'{x!", "a", "(a[':'])", ":10}'"],
    ["f'{value!", "r", "r y", "}'"],
    ["f'{x!", "a", "# gap\n a", "}'"],
    ["f'{x:{nested:{", "deep", "deep:{extra}", "}}}'"],
    ["f'{", "(lambda x: x)", "lambda x: x", "}'"],
    ["f'{data[", "'key']", "'key'", ":>3}'"],
    ["f'{{x", "}}", "}", "'"],
  ])
    repair(prefix, intact, damaged, suffix);
  for (const prefix of ["'", "f'", "t'"]) {
    repair(`${prefix}\\N{`, "LINE FEED", "", "}'");
    repair(`${prefix}\\N{SPACE`, "}", "", "'");
    repair(`${prefix}\\x`, "AF", "F", "'");
    repair(`${prefix}\\U`, "0010FFFF", "00110000", "'");
  }
  repair("b'", "abc", "あ", "'");
});

test("Removing a width field turns following doubled braces into a dictionary field", () => {
  const edit = editHistory('f"{x:{w}{{}}}"');
  const dictionary = edit(0, 5, "{w}", "");
  assert.equal(dictionary.descendantsOfType("dictionary")[0]?.text, "{}");
  const restored = edit(0, 5, "", "{w}");
  assert.deepEqual(
    restored
      .descendantsOfType("escaped_brace")
      .map((node) => [node.text, node.parent?.type]),
    [
      ["{{", "format_spec"],
      ["}}", "formatted_string"],
    ],
  );
});

test("Indenting an else suite reassigns it from the outer to the inner conditional", () => {
  const edit = editHistory("if a:\n    if b: pass\nelse: pass\n");
  edit(2, 0, "", "    ");
  edit(2, 0, "    ", "");
});

test("A colon before equals starts a walrus inside a subscript and a format spec at field level", () => {
  const edit = editHistory("f'{items[i:2]:=4}'");
  const walrus = edit(0, 11, "", "=");
  assert.equal(
    walrus.descendantsOfType("assignment_expression")[0]?.text,
    "i:=2",
  );
  assert.equal(walrus.descendantsOfType("format_spec")[0]?.text, ":=4");
  const slice = edit(0, 11, "=", "");
  assert.equal(slice.descendantsOfType("slice")[0]?.text, "i:2");
});

test("An explicit continuation needs both its newline and a following physical line", () => {
  for (const newline of ["\n", "\r", "\r\n"]) {
    const prefix = "x + \\";
    const suffix = `${newline} 2`;
    repair(prefix, suffix, "");
    repair(prefix, suffix, newline);
    repair("x\\", newline + newline, newline);
  }
});

test("Editing a continued comment or its leading indentation reassigns the statement to its suite", () => {
  const edit = editHistory(
    ["if ok:", "    start()", "\\", "    \\", "# pass", "finish()", ""].join(
      "\r\n",
    ),
  );
  const root = edit(4, 0, "# ", "");
  const [pass] = root.descendantsOfType("pass_statement");
  assert.equal(pass.parent?.type, "suite");
  assert.deepEqual(pass.startPosition, { row: 4, column: 0 });
  assert.deepEqual(pass.endPosition, { row: 4, column: 4 });
  const dedented = edit(3, 0, "    ", "");
  assert.equal(
    dedented.descendantsOfType("pass_statement")[0]?.parent?.type,
    "file",
  );
  edit(3, 0, "", "    ");
  edit(4, 0, "", "# ");
});

test("Editing the code after comments regroups the code before them", () => {
  for (const [source, row, column, removed, inserted] of [
    ["if a: b\n# c\n", 2, 0, "", "else: d\n"],
    ["if a: b\n# c else: d\n", 1, 3, " ", "\n"],
    ["from __future__ import a\n# c\n", 2, 0, "", "from __future__ import b"],
    ["(a or b # c\n)", 1, 0, "", "and d"],
    ["(a or b # c\n\n    )", 2, 4, "", "and d"],
    ["(a or b # c and d\n)", 0, 11, " ", "\n"],
    ["(a # b\n# c\n.d) = e", 2, 0, ".d", ""],
    ["del [a\n# b\n\n# c\n[0]]", 4, 0, "[0]", ""],
  ])
    editHistory(source)(row, column, removed, inserted);
});

test("Completing the first token of a line puts the line back into the open brackets", () => {
  for (const [source, row, column, inserted] of [
    ["match x:\n    case y: g([a\ni b])", 2, 1, "n"],
    ["class C:\n    def f(): g(h(a\n\no", 3, 1, "r b))"],
    ["match x:\n    case y: a | f'{b\n!}'", 2, 1, "r"],
  ])
    editHistory(source)(row, column, "", inserted);
});

test("raw prefix edits merge escape spelling with the surrounding string", () => {
  const edit = editHistory('r"abc\\u0041def"');
  const plain = edit(0, 0, "r", "");
  assert.deepEqual(
    plain.descendantsOfType("escape_digits").map((n) => n.text),
    ["0041"],
  );
  const bytes = edit(0, 0, "", "b");
  assert.deepEqual(
    bytes.descendantsOfType("escape_sequence").map((n) => n.text),
    ["\\u"],
  );
  const raw = edit(0, 0, "b", "r");
  assert.deepEqual(
    raw.descendantsOfType("string_content").map((n) => n.text),
    ["abc\\u0041def"],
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

test("Completing a quoted field before a case restores the sibling clause", () => {
  const edit = editHistory(
    "match x:\n    case 1: y = f'{x}'\n    case _: pass",
  );
  edit(1, 20, "}'", "", true);
  const restored = edit(1, 20, "", "}'");
  assert.equal(restored.hasError, false);
  assert.equal(restored.descendantsOfType("case_clause").length, 2);
});

test("Editing a reference into a binding preserves the spelling of __debug__", () => {
  for (const name of ["__debug__", "__ｄｅｂｕｇ__", "_＿ｄebᵘg＿＿"]) {
    const source = `obj.${name}`;
    const edit = editHistory(source);
    const root = edit(0, source.length, "", " = 1");
    assert.equal(root.firstNamedChild?.type, "assignment");
    const [attribute] = root.descendantsOfType("attribute");
    assert.equal(attribute.childForFieldName("name")?.text, name);
    edit(0, source.length, " = 1", "");
    const rename = editHistory(`def ${name}x(): pass`);
    const renamed = rename(0, 4 + name.length, "x", "");
    assert.equal(
      renamed.firstNamedChild?.childForFieldName("name")?.text,
      name,
    );
  }
});

test("Editing a future import preamble reclassifies its position, module and feature", () => {
  const source = "from __future__ import annotations\nx = 1\n";
  const edit = editHistory(source);
  for (const prefix of ["pass\n", "pass; "]) {
    const root = edit(0, 0, "", prefix, true);
    assert.deepEqual(
      snapshot(root),
      snapshot(createParser().parse(prefix + source).rootNode),
    );
    edit(0, 0, prefix, "");
  }
  edit(0, 0, "", '"doc"\n');
  edit(0, 0, "", "b", true);
  edit(0, 0, "b", "");
  edit(1, 23, "annotations", "braces");
  edit(1, 15, "", ".tools");
  edit(1, 15, ".tools", "");
  edit(1, 23, "braces", "division");
});

test("Adding and removing the Barry future import changes inequality inside a later function", () => {
  const directive = "from __future__ import barry_as_FLUFL\n";
  const edit = editHistory("def unequal(a, b):\n    return a != b\n");
  edit(0, 0, "", directive, true);
  const enabled = edit(2, 13, "!=", "<>");
  assert.equal(
    enabled.descendantsOfType("comparison")[0]?.childForFieldName("operator")
      ?.type,
    "<>",
  );
  edit(0, 23, "barry_as_FLUFL", "braces", true);
  edit(0, 23, "braces", "barry_as_FLUFL");
  edit(0, 0, directive, "", true);
  const disabled = edit(1, 13, "<>", "!=");
  assert.equal(
    disabled.descendantsOfType("comparison")[0]?.childForFieldName("operator")
      ?.type,
    "!=",
  );
});
