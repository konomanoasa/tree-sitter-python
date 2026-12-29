import assert from "node:assert/strict";
import { after, before } from "node:test";
import Parser from "tree-sitter";
import language from "../../bindings/node/index.js";
import { buildParser, createTreeSitter } from "../../scripts/tree-sitter.js";

export function createParser() {
  const parser = new Parser();
  parser.setLanguage(language);
  return parser;
}

function point(source, index) {
  const lines = source.slice(0, index).split("\n");
  return { row: lines.length - 1, column: lines.at(-1).length };
}

function editTree(tree, source, startIndex, deleteCount, insert) {
  const oldEndIndex = startIndex + deleteCount;
  assert.ok(
    startIndex >= 0 && deleteCount >= 0 && oldEndIndex <= source.length,
  );
  const newEndIndex = startIndex + insert.length;
  const next = source.slice(0, startIndex) + insert + source.slice(oldEndIndex);
  tree.edit({
    startIndex,
    oldEndIndex,
    newEndIndex,
    startPosition: point(source, startIndex),
    oldEndPosition: point(source, oldEndIndex),
    newEndPosition: point(next, newEndIndex),
  });
  return next;
}

export function editSource(tree, source, row, column, removed, inserted) {
  const lines = source.split("\n");
  const offset =
    lines.slice(0, row).reduce((length, line) => length + line.length + 1, 0) +
    column;
  assert.equal(source.slice(offset, offset + removed.length), removed);
  return editTree(tree, source, offset, removed.length, inserted);
}

export function createCliParser() {
  const runner = createTreeSitter();
  after(() => runner.close());

  let library;
  before(() => {
    library = buildParser(runner);
  });

  return function parse(input, edits = [], expectedStatus = 0) {
    const result = runner.run(
      ["parse", "--lib-path", library, "--lang-name", "python", ...edits],
      { input },
    );
    assert.ifError(result.error);
    assert.equal(result.status, expectedStatus, result.stderr);
    return result.stdout.split("\nstdin\t", 1)[0];
  };
}
