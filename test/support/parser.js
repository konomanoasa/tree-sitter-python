import assert from "node:assert/strict";
import python from "@konomanoasa/tree-sitter-python";
import Parser from "tree-sitter";

export function createParser() {
  const parser = new Parser();
  parser.setLanguage(python);
  return parser;
}

export function snapshot(node) {
  return [
    node.type,
    node.isNamed,
    node.isMissing,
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
