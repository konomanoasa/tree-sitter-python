import assert from "node:assert/strict";
import { test } from "node:test";
import { createCliParser, createParser } from "./support/parser.js";

const parse = createCliParser();

test("An unmatched closer on an indented line is rejected", () => {
  const clean = "x=1\n\ny=1";
  const damaged = "x=1\n }\ny=1";
  assert.equal(parse(damaged, [], 1), parse(damaged, [], 1));
  parse(clean, ["--edits", "4 0  }"], 1);
  assert.equal(parse(damaged, ["--edits", "4 2 "]), parse(clean));
});

test("format fields separate delimiters, conversion spellings, nested fields and continuous format text", () => {
  const parser = createParser();
  const leaves = (node) =>
    node.childCount ? node.children.flatMap(leaves) : [node.text];
  for (const [body, expected] of Object.entries({
    "{2:03d}": ["{", "2", ":", "03d", "}"],
    "{x:>8}": ["{", "x", ":", ">8", "}"],
    "{ x = !r:>8}": ["{", "x", "=", "!", "r", ":", ">8", "}"],
    "{x!𝐫:>8}": ["{", "x", "!", "𝐫", ":", ">8", "}"],
    "{x:>10.{p}f}": ["{", "x", ":", ">10.", "{", "p", "}", "f", "}"],
    "{x:ab\\x41cd}": ["{", "x", ":", "ab", "\\x", "41", "cd", "}"],
    "{𝒜:>8}": ["{", "𝒜", ":", ">8", "}"],
  })) {
    const source = `f'${body}'`;
    for (const bufferSize of [2, 32768]) {
      const root = parser.parse(source, null, { bufferSize }).rootNode;
      assert.equal(root.hasError, false, source);

      assert.deepEqual(
        leaves(root.descendantsOfType("replacement_field")[0]),
        expected,
        source,
      );
    }
  }
});

test("A terminal backslash inside comment or string text stays in that token with or without a newline", () => {
  const parser = createParser();
  for (const prefix of [
    "# text",
    '"text',
    'r"text',
    'b"text',
    'f"text',
    't"{x:',
  ]) {
    for (const ending of ["\\", "\\\n"]) {
      const root = parser.parse(prefix + ending).rootNode;
      assert.equal(root.descendantsOfType("line_continuation").length, 0);
    }
  }
});

test("An unfinished continuation after a string or in a field requires recovery", () => {
  const parser = createParser();
  for (const source of ["'a'\\", 'f"{x\\'])
    assert.equal(parser.parse(source).rootNode.hasError, true, source);
});

test("A backslash followed by a space, a name or a NUL cannot start a line continuation", () => {
  const parser = createParser();
  for (const source of ["x\\ ", "x\\y", "x\\\0"]) {
    const root = parser.parse(source).rootNode;
    assert.equal(root.hasError, true);
    assert.equal(root.descendantsOfType("line_continuation").length, 0);
  }
});

test("Only and, else, for, if, in, is, not and or can directly follow a number", () => {
  const parser = createParser();
  for (const source of [
    "x = 0b1if y else 2",
    "x = [1jfor y in z]",
    "x = 1e5not in y",
    "x = a if 1.5else b",
  ])
    assert.equal(parser.parse(source).rootNode.hasError, false, source);
  for (const source of [
    "with 0as x: pass",
    "with 0b1as x: pass",
    "match v:\n    case 1.as y: pass",
    "raise 1e5from x",
    "[y for x in z if 1jasync for w in v]",
  ])
    assert.equal(parser.parse(source).rootNode.hasError, true, source);
});

test("Names normalizing to singleton constants are invalid in identifier positions", () => {
  const parser = createParser();
  for (const name of ["Ｎｏｎｅ", "ᵀrue", "Falſe"]) {
    for (const source of [
      name,
      `${name} = 1`,
      `obj.${name}`,
      `def f(${name}): pass`,
    ])
      assert.equal(parser.parse(source).rootNode.hasError, true, source);
  }
  for (const name of ["ｉｆ", "Ｎｏｎ", "ℕonex", "false"]) {
    const root = parser.parse(`${name} = True`).rootNode;
    assert.equal(root.hasError, false, name);
    const assignment = root.firstNamedChild;
    assert.equal(assignment?.childForFieldName("target")?.text, name);
    assert.equal(assignment?.childForFieldName("value")?.type, "boolean");
  }
});

test("An underscore opens a closed pattern only as the wildcard but may open a mapping key", () => {
  const parser = createParser();
  for (const pattern of ["_()", "_.x", "C(_.x)", "{'k': _.x}", "_.x | a"]) {
    const source = `match x:\n    case ${pattern}: pass\n`;
    assert.ok(parser.parse(source).rootNode.hasError, source);
  }
  const root = parser.parse(
    "match x:\n    case {_.a: a._()} | C(_=_): pass\n",
  ).rootNode;
  assert.equal(root.hasError, false);
  assert.deepEqual(
    root.descendantsOfType("value_pattern").map((node) => node.text),
    ["_.a", "a._"],
  );
});

test("An assignment cannot obtain a value from a continuation at EOF", () => {
  const parser = createParser();
  for (const newline of ["\n", "\r\n", "\r"]) {
    const continued = `x = \\${newline}\\${newline}`;
    assert.equal(parser.parse(continued).rootNode.hasError, true, continued);
    assert.equal(
      parser.parse(`${continued}1`).rootNode.hasError,
      false,
      continued,
    );
  }
});

test("Duplicate keywords and equal literal keys retain each source entry", () => {
  const parser = createParser();
  for (const [source, owner, item, field, first, second] of [
    [
      "f(x=1, ｘ=2)",
      "argument_list",
      "keyword_argument",
      "name",
      "x=1",
      "ｘ=2",
    ],
    [
      "class C(B, x=1, ｘ=2): pass",
      "argument_list",
      "keyword_argument",
      "name",
      "x=1",
      "ｘ=2",
    ],
    [
      "match v:\n    case C(x=a, ｘ=b): pass",
      "class_pattern",
      "keyword_pattern",
      "name",
      "x=a",
      "ｘ=b",
    ],
    [
      "match v:\n    case {1: a, True: b}: pass",
      "mapping_pattern",
      "key_pattern",
      "key",
      "1: a",
      "True: b",
    ],
  ]) {
    const root = parser.parse(source).rootNode;
    assert.equal(root.hasError, false, source);
    const entries = [first, second];
    const [container] = root.descendantsOfType(owner);
    const items = container.namedChildren.filter((node) => node.type === item);
    assert.deepEqual(
      items.map((node) => node.text),
      entries,
    );
    for (const [index, entry] of entries.entries()) {
      const start = source.indexOf(entry);
      const spelling = entry.split(/[=:]/)[0];
      const node = items[index];
      const key = node.childForFieldName(field);
      assert.ok(key);
      assert.deepEqual(
        [node.startIndex, node.endIndex],
        [start, start + entry.length],
      );
      assert.deepEqual(
        [key.text, key.startIndex, key.endIndex],
        [spelling, start, start + spelling.length],
      );
    }
  }
});

test("Bindings, deletion targets and keyword names retain __debug__ as an identifier", () => {
  const parser = createParser();
  for (const source of [
    "__debug__ = 1",
    "a, [*__debug__] = xs",
    "__debug__: T",
    "(__debug__): T = 1",
    "(obj.__debug__): T",
    "obj.__debug__ += 1",
    "del obj.__debug__",
    "del (__debug__, a)",
    "( __debug__ := 1 )",
    "for __debug__ in xs: pass",
    "[a for obj.__debug__ in xs]",
    "with x as __debug__: pass",
    "try: pass\nexcept E as __debug__: pass",
    "def __debug__(): pass",
    "class __debug__: pass",
    "def f(*__debug__): pass",
    "lambda **__debug__: x",
    "type __debug__ = T",
    "type A[__debug__] = T",
    "import __debug__.m",
    "from m import __debug__",
    "import m as __debug__",
    "from m import a as __debug__",
    "f(__debug__=1)",
    "class C(__debug__=1): pass",
    "match x:\n    case __debug__: pass",
    "match x:\n    case C(__debug__=p): pass",
    "match x:\n    case [*__debug__]: pass",
    "match x:\n    case {**__debug__}: pass",
    "match x:\n    case _ as __debug__: pass",
    "from __future__ import __debug__",
  ]) {
    const root = parser.parse(source).rootNode;
    assert.equal(root.hasError, false, source);
    assert.ok(
      root
        .descendantsOfType("identifier")
        .some((node) => node.text === "__debug__"),
      source,
    );
  }
});

test("Reading __debug__ retains its identifier spelling in expressions, imports and patterns", () => {
  const parser = createParser();
  for (const source of [
    "__debug__",
    "global __debug__",
    "obj.__debug__.x = 1",
    "del __debug__.x",
    "__debug__[0] = 1",
    "a[__debug__] = 1",
    "import __debug__.m as alias",
    "import m.__debug__",
    "from __debug__ import x",
    "from m import __debug__ as y",
    "match x:\n    case __debug__(): pass",
    "match x:\n    case C.__debug__: pass",
    "match x:\n    case {__debug__.k: p}: pass",
  ]) {
    const root = parser.parse(source).rootNode;
    assert.equal(root.hasError, false, source);
    assert.ok(
      root.descendantsOfType("identifier").some((n) => n.text === "__debug__"),
      source,
    );
  }
  for (const name of [
    "_",
    "__",
    "__debug__",
    "__ｄｅｂｕｇ__",
    "__debug_",
    "__debug___",
    "__Debug__",
    "__debug__値",
    "__ｄｅｂｕｇ__x",
  ]) {
    const root = parser.parse(`${name} = 1`).rootNode;
    assert.equal(root.hasError, false, name);
    assert.equal(root.firstNamedChild?.childForFieldName("target")?.text, name);
  }
});

test("Nested parentheses retain __debug__ as an annotation target without a value", () => {
  const parser = createParser();
  for (const target of ["(__debug__)", "((__debug__))"]) {
    const root = parser.parse(`${target}: T`).rootNode;
    assert.equal(root.hasError, false, target);
    const annotated = root.firstNamedChild;
    assert.equal(annotated?.type, "annotated_assignment");
    const node = annotated.childForFieldName("target");
    assert.deepEqual(
      [node?.type, node?.text],
      ["parenthesized_target", target],
    );
  }
});

test("A grouped target can start an attribute or subscript everywhere except in an annotated target", () => {
  const parser = createParser();
  for (const target of [
    "(a).b",
    "(a)[0]",
    "((a)).b",
    "(a[0]).b.c",
    "(a.b)(c).d",
    "(__debug__).b",
  ]) {
    for (const source of [`${target}: T`, `${target}: T = 1`])
      assert.equal(parser.parse(source).rootNode.hasError, true, source);
    for (const source of [
      `${target} = 1`,
      `${target} += 1`,
      `${target}, c = d`,
      `del ${target}, (${target})`,
      `for ${target} in c: pass`,
      `with c as ${target}: pass`,
      `${target}`,
      `(${target}): T`,
    ])
      assert.equal(parser.parse(source).rootNode.hasError, false, source);
  }
});

test("Parentheses around another expression can start an annotated target", () => {
  const parser = createParser();
  for (const [target, type] of [
    ["(a + b).c", "attribute"],
    ["(a, b)[0]", "subscript"],
    ["(a()).b", "attribute"],
    ["(a := b)[0]", "subscript"],
    ["a[(b)].c", "attribute"],
  ]) {
    const root = parser.parse(`${target}: T`).rootNode;
    assert.equal(root.hasError, false, target);
    const annotated = root.firstNamedChild;
    assert.equal(annotated?.type, "annotated_assignment");
    const node = annotated.childForFieldName("target");
    assert.deepEqual([node?.type, node?.text], [type, target]);
  }
});

test("Only the first two nested replacement fields of a string can have a debug marker", () => {
  const parser = createParser();
  for (const source of [
    "f'{a:{b:{c=}}}'",
    "t'{a:{b:{c=!r:d}}}'",
    "rf'''{a:{b:{c = }}}'''",
  ])
    assert.equal(parser.parse(source).rootNode.hasError, true, source);
  for (const { source, markers } of [
    { source: "f'{a=:{b=}}'", markers: 2 },
    { source: "f'{a:{b=:{c}}}'", markers: 1 },
    { source: "f'{a:{b:{c == d}}}'", markers: 0 },
    { source: "f'{a:{b:{f\"{c=}\"}}}'", markers: 1 },
  ]) {
    const root = parser.parse(source).rootNode;
    assert.equal(root.hasError, false, source);
    assert.equal(root.descendantsOfType("=").length, markers, source);
  }
});

test("Future imports retain the module, unknown features, original spellings and aliases", () => {
  const features = [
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
    "ａｎｎｏｔａｔｉｏｎｓ",
    "neﬆed_scopes",
    "dⅳision",
    "annotationsＸ",
    "braces",
    "unknown_feature_with_a_long_name",
    "新機能",
    "match",
    "nope",
  ];
  const statement = createParser().parse(
    `from __ｆｕｔｕｒｅ__ import (\n  ${features.join(", ")} as enabled,\n)\n`,
  ).rootNode;
  assert.equal(statement.hasError, false);
  const owner = statement.firstNamedChild;
  assert.ok(owner);
  assert.equal(owner.type, "from_import_statement");
  assert.equal(owner.childForFieldName("module")?.text, "__ｆｕｔｕｒｅ__");
  const items = owner.descendantsOfType("from_import_item");
  assert.deepEqual(
    items.map((item) => item.childForFieldName("name")?.text),
    features,
  );
  assert.equal(items.at(-1)?.childForFieldName("alias")?.text, "enabled");
});

test("Only the imported Barry feature switches inequality in replacement fields", () => {
  const parser = createParser();
  for (const [preamble, operator] of [
    ["", "!="],
    [
      "from __ｆｕｔｕｒｅ__ import ｂａｒｒｙ_as_FLUFL as alternate\nfrom __future__ import division",
      "<>",
    ],
    ["from __future__ import (braces, barry_as_FLUFL, nope)", "<>"],
    ["from __future__ import barry_as_FLUFLx", "!="],
    ["from __future__ import annotations as barry_as_FLUFL", "!="],
    ["from .__future__ import barry_as_FLUFL", "!="],
    ["from __future__.tools import barry_as_FLUFL", "!="],
  ]) {
    for (const spelling of ["!=", "<>"]) {
      const source = `${preamble}\nf"{x ${spelling} y!r}"`;
      assert.equal(
        parser.parse(source).rootNode.hasError,
        spelling !== operator,
        source,
      );
    }
  }
});

test("Only a module docstring and preceding future statements may precede a future import", () => {
  const parser = createParser();
  const statement = "from __future__ import annotations";
  for (const prefix of [
    "",
    "# comment\n\n",
    '((r"one"\n "two")); ',
    '"doc"\n# comment\n\n',
    `${statement}; `,
    `${statement};\n`,
    `"doc"; ${statement}\n`,
  ]) {
    const source = `${prefix}${statement}; x = 1\n`;
    assert.equal(parser.parse(source).rootNode.hasError, false, source);
  }
  for (const prefix of [
    "pass\n",
    "pass; ",
    "if ready: ",
    "def f():\n    ",
    '"doc"; "two"; ',
    'b"bytes"\n',
    'f"text"\n',
    't"text"\n',
    '"a" + "b"\n',
    '("tuple",)\n',
    `${statement}; pass\n`,
  ]) {
    const source = prefix + statement;
    assert.equal(parser.parse(source).rootNode.hasError, true, source);
  }
});

test("Future imports require named items and follow the ordinary import syntax", () => {
  const parser = createParser();
  for (const item of [
    "*",
    "divisionas x",
    "if",
    "3d",
    "(division, nope as class)",
  ]) {
    const source = `from __future__ import ${item}`;
    assert.equal(parser.parse(source).rootNode.hasError, true, source);
  }
  for (const statement of [
    "from .__future__ import braces",
    "from __future__.tools import *",
    "from __future__ \\\n .tools import nope",
    "from __future__x import nope",
    "import __future__",
  ])
    assert.equal(
      parser.parse(`pass\n${statement}`).rootNode.hasError,
      false,
      statement,
    );
});
