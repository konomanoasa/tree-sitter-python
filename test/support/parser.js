import assert from "node:assert/strict";
import { after, before } from "node:test";
import python from "@konomanoasa/tree-sitter-python";
import Parser from "tree-sitter";
import { buildParser, createTreeSitter } from "../../scripts/tree-sitter.js";

export function createParser() {
  const parser = new Parser();
  parser.setLanguage(python);
  return parser;
}

export function editSource(tree, source, row, column, removed, inserted) {
  const lines = source.split("\n");
  const offset =
    lines.slice(0, row).reduce((length, line) => length + line.length + 1, 0) +
    column;
  assert.equal(source.slice(offset, offset + removed.length), removed);
  const endPosition = (text) => {
    const endLines = text.split("\n");
    return {
      row: row + endLines.length - 1,
      column:
        endLines.length === 1 ? column + text.length : endLines.at(-1).length,
    };
  };
  tree.edit({
    startIndex: offset,
    oldEndIndex: offset + removed.length,
    newEndIndex: offset + inserted.length,
    startPosition: { row, column },
    oldEndPosition: endPosition(removed),
    newEndPosition: endPosition(inserted),
  });
  return (
    source.slice(0, offset) + inserted + source.slice(offset + removed.length)
  );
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
