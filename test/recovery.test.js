import assert from "node:assert/strict";
import { writeFileSync } from "node:fs";
import { join } from "node:path";
import { test } from "node:test";
import { buildParser, createTreeSitter } from "../scripts/tree-sitter.js";
import { snapshot } from "./support/cst.js";
import { createParser, editSource } from "./support/parser.js";

const before = "before = 0";
const after = "after = 2";
const both = [before, after];

function surround(statement) {
  return [before, statement, after, ""].join("\n");
}

function assertRetained(root, source, statements) {
  for (const statement of statements) {
    assert.equal(root.type, "file", source);
    assert.ok(
      root.namedChildren.some(
        (node) =>
          node.type === "assignment" &&
          !node.hasError &&
          node.text === statement &&
          node.startIndex === source.indexOf(statement),
      ),
      `Missing top-level ${statement} in:\n${source}`,
    );
  }
}

const nulCases = [
  { position: "in a trailing comment", damaged: "x = 1  # a\0b" },
  { position: "at the end of a comment", damaged: "# a\0" },
  { position: "in a short string", damaged: "x = 'a\0b'" },
  { position: "before an escaped quote", damaged: "x = 'a\0\\'b'" },
  { position: "before a continued line", damaged: "x = 'a\0\\\nb'" },
  { position: "in a triple-quoted string", damaged: "x = '''a\0b\nc'''" },
  { position: "before a field's closing brace", damaged: "x = f'{v\0}'" },
  { position: "in format text", damaged: "x = t'{v:a\0b}'" },
  { position: "in place of a closing quote", damaged: "x = 'a\0", remove: "'" },
  {
    position: "in place of a closing quote before a call's final line",
    damaged: "fn('a\0\n)",
    remove: "'",
  },
];

for (const {
  name,
  statement,
  at: [row, column],
  remove,
  insert,
  kept,
} of [
  ...nulCases.map(({ position, damaged, remove = "" }) => ({
    name: `A NUL ${position} preserves both neighboring assignments`,
    statement: damaged.replace("\0", remove),
    at: [1, damaged.indexOf("\0")],
    remove,
    insert: "\0",
    kept: both,
  })),
  {
    name: "Replacing the quote before a same-line closing parenthesis preserves the preceding assignment",
    statement: "fn('a')",
    at: [1, 5],
    remove: "'",
    insert: "\0",
    kept: [before],
  },
  {
    name: "Excess top-level indentation preserves both neighboring assignments",
    statement: "value = 1",
    at: [1, 0],
    remove: "",
    insert: "    ",
    kept: both,
  },
  {
    name: "An inconsistent dedent preserves the assignments before and after the suite",
    statement: "if ready:\n    pass\nvalue = 1",
    at: [3, 0],
    remove: "",
    insert: "  ",
    kept: both,
  },
  {
    name: "An assignment outdented to the case header level preserves both neighbors of match",
    statement:
      "match subject:\n    case True:\n        pass\n        value = 1",
    at: [4, 0],
    remove: "    ",
    insert: "",
    kept: both,
  },
  {
    name: "An overindented second case preserves both neighbors of match",
    statement: "match x:\n    case 1: pass\n    case 2: pass",
    at: [3, 0],
    remove: "",
    insert: "    ",
    kept: both,
  },
  {
    name: "A missing colon on the second case preserves both neighbors of match",
    statement: "match x:\n    case 1: pass\n    case 2:\n        pass",
    at: [3, 10],
    remove: ":",
    insert: "",
    kept: both,
  },
  {
    name: "A missing bracket before an except* header preserves the assignment preceding try",
    statement:
      "try:\n    if a: pass\n    elif b:\n        x = [w]\nexcept* E: pass",
    at: [4, 14],
    remove: "]",
    insert: "",
    kept: [before],
  },
  {
    name: "A missing multiline call closer preserves the preceding assignment",
    statement: "value = fn(\n    x,\n    y)",
    at: [3, 5],
    remove: ")",
    insert: "",
    kept: [before],
  },
  {
    name: "A missing header colon before pass preserves both neighboring assignments",
    statement: "if ready:\n    pass",
    at: [1, 8],
    remove: ":",
    insert: "",
    kept: both,
  },
]) {
  test(name, () => {
    const parser = createParser();
    const source = surround(statement);
    let tree = parser.parse(source);
    assert.equal(tree.rootNode.hasError, false);
    const original = snapshot(tree.rootNode);
    const damaged = editSource(tree, source, row, column, remove, insert);
    tree = parser.parse(damaged, tree);
    for (const root of [
      tree.rootNode,
      createParser().parse(damaged).rootNode,
    ]) {
      assert.equal(root.hasError, true, damaged);
      assertRetained(root, damaged, kept);
    }
    const restored = editSource(tree, damaged, row, column, insert, remove);
    assert.equal(restored, source);
    const root = parser.parse(restored, tree).rootNode;
    assert.equal(root.hasError, false);
    assertRetained(root, restored, both);
    assert.deepEqual(snapshot(root), original);
  });
}

test("Unclosed parentheses in a function preserve the preceding assignment and repairing them restores both definitions", () => {
  for (const depth of [1, 13]) {
    const closers = ")".repeat(depth);
    const source = `${before}\ndef first():\n    pass\n    call${"(".repeat(depth)}\n        x,${closers}\ndef second():\n    pass\n`;
    const parser = createParser();
    let tree = parser.parse(source);
    assert.equal(tree.rootNode.hasError, false);
    const original = snapshot(tree.rootNode);
    const damaged = editSource(tree, source, 4, 10, closers, "");
    tree = parser.parse(damaged, tree);
    for (const root of [
      tree.rootNode,
      createParser().parse(damaged).rootNode,
    ]) {
      assert.equal(root.hasError, true);
      assertRetained(root, damaged, [before]);
    }
    const restored = editSource(tree, damaged, 4, 10, "", closers);
    assert.equal(restored, source);
    const root = parser.parse(restored, tree).rootNode;
    assert.equal(root.hasError, false);
    assertRetained(root, source, [before]);
    assert.deepEqual(
      root.namedChildren
        .slice(1)
        .map((node) => [node.type, node.childForFieldName("name")?.text]),
      [
        ["function_definition", "first"],
        ["function_definition", "second"],
      ],
    );
    assert.deepEqual(snapshot(root), original);
  }
});

test("A real closer after a missing operand ends the multiline call before the next assignment", () => {
  const source = surround("value = fn(\n    x +\n)");
  const root = createParser().parse(source).rootNode;
  assert.equal(root.hasError, true);
  assertRetained(root, source, both);
  const [args] = root.descendantsOfType("argument_list");
  assert.equal(args?.lastChild?.type, ")");
  assert.equal(args.lastChild.text, ")");
  assert.equal(args.endIndex, source.indexOf(")") + 1);
});

test("After a stray closer the line continuation, quoted text and trailing comment keep their boundaries", () => {
  const source = surround(
    ["value ) \\", " 'quoted ) # text' # tail"].join("\n"),
  );
  const root = createParser().parse(source).rootNode;
  assert.equal(root.hasError, true);
  assertRetained(root, source, both);
  assert.deepEqual(
    root.descendantsOfType("line_continuation").map((node) => node.text),
    ["\\\n"],
  );
  assert.deepEqual(
    root.descendantsOfType("string_literal").map((node) => node.text),
    ["'quoted ) # text'"],
  );
  assert.deepEqual(
    root.descendantsOfType("comment").map((node) => node.text),
    ["# tail"],
  );
});

test("After NUL an escaped quote and a continued line keep the first hash inside the string", () => {
  const source = surround("x = 'a\0\\'\\\n# inside' # a\0b");
  const root = createParser().parse(source).rootNode;
  assert.equal(root.hasError, true);
  assertRetained(root, source, both);
  assert.deepEqual(
    root.descendantsOfType("string_literal").map((node) => node.text),
    ["'a\0\\'\\\n# inside'"],
  );
  assert.deepEqual(
    root.descendantsOfType("comment").map((node) => node.text),
    ["# a\0b"],
  );
});

test("A line resembling an assignment stays in the content of an unfinished triple-quoted string", () => {
  for (const statement of ['value = """first', 'value = """first""\0"']) {
    const source = surround(statement);
    const root = createParser().parse(source).rootNode;
    assert.equal(root.hasError, true, source);
    assertRetained(root, source, [before]);
    const start = source.indexOf(after);
    assert.ok(
      root
        .descendantsOfType("string_content")
        .some(
          (node) =>
            node.startIndex <= start && node.endIndex >= start + after.length,
        ),
      source,
    );
  }
});

test("CLI recovery retains both neighbors around interrupted tokens, layout errors and a missing colon", () => {
  using runner = createTreeSitter();
  const library = buildParser(runner);
  const query = join(runner.directory, "assignments.scm");
  const input = join(runner.directory, "input.py");
  const language = ["--lib-path", library, "--lang-name", "python"];
  writeFileSync(
    query,
    "(file (assignment target: (identifier) value: (integer)) @statement)",
  );
  for (const statement of [
    ...nulCases.map(({ damaged }) => damaged),
    "    value = 1",
    "if ready:\n    pass\n  value = 1",
    "match subject:\n    case True:\n        pass\n    value = 1",
    "match x:\n    case 1: pass\n    case 2\n        pass",
    "if ready\n    pass",
  ]) {
    writeFileSync(input, surround(statement));
    const parsed = runner.run(["parse", ...language, input]);
    assert.ifError(parsed.error);
    assert.equal(parsed.status, 1, parsed.stderr);
    const captures = runner.run([
      "query",
      ...language,
      "--captures",
      query,
      input,
    ]);
    assert.ifError(captures.error);
    assert.equal(captures.status, 0, captures.stderr);
    for (const text of both)
      assert.ok(captures.stdout.includes(`text: \`${text}\``), captures.stdout);
  }
});
