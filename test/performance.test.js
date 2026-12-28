import assert from "node:assert/strict";
import { writeFileSync } from "node:fs";
import { join } from "node:path";
import { test } from "node:test";
import {
  buildParser,
  createTreeSitter,
  grammars,
} from "../scripts/tree-sitter.js";

const warmupSamples = 1;
const measurementSamples = 3;
const parseTimeoutMs = 60_000;
const sizes = [256, 512, 1024];
const maximumDurationMultiplier = 8;
const scalingSlackMs = 100;

function workload(size) {
  const side = "    x = 1\n".repeat(size / 2);
  return {
    prefix: "def f():\n" + side,
    focus: "    value = (\n        2\n    )\n",
    suffix: side,
    local: ["2", "3"],
    structure: [")", ""],
  };
}

function createTimer(runner, grammar) {
  const library = buildParser(runner);
  const path = join(runner.directory, "input");
  const command = [
    "parse",
    "--lib-path",
    library,
    "--lang-name",
    grammar.name,
    "--encoding",
    "utf8",
    "--quiet",
    "--time",
  ];
  return (operation, source, edit) => {
    writeFileSync(path, source);
    const args = [...command];
    if (edit)
      args.push("--edits", `${edit.byte} ${edit.deleteBytes} ${edit.insert}`);
    args.push("--", path);
    const timing = edit ? /\bEdit: +([0-9.]+) ms/ : /\bParse: +([0-9.]+) ms/;
    const description = `${operation}, ${Buffer.byteLength(source)} bytes`;
    const samples = [];
    for (let run = 0; run < warmupSamples + measurementSamples; run++) {
      const result = runner.run(args, { timeout: parseTimeoutMs });
      assert.ifError(result.error);
      const output = `${description}\n${result.stdout}${result.stderr}`;
      assert.equal(result.signal, null, output);
      assert.ok(
        result.status === 0 ||
          (operation === "structure" && result.status === 1),
        output,
      );
      const ms = Number(result.stdout.match(timing)?.[1]);
      assert.ok(Number.isFinite(ms), output);
      if (run >= warmupSamples) samples.push(ms);
    }
    return samples.sort((a, b) => a - b)[Math.floor(samples.length / 2)];
  };
}

function measure(time, { prefix, focus, suffix, local, structure }) {
  const source = prefix + focus + suffix;
  function edit([remove, insert]) {
    const index = focus.indexOf(remove);
    assert.ok(index >= 0, remove);
    return {
      byte: Buffer.byteLength(prefix + focus.slice(0, index)),
      deleteBytes: Buffer.byteLength(remove),
      insert,
    };
  }

  const change = edit(structure);
  const [remove, insert] = structure;
  const changed = prefix + focus.replace(remove, () => insert) + suffix;
  const repair = {
    byte: change.byte,
    deleteBytes: Buffer.byteLength(insert),
    insert: remove,
  };
  return {
    bytes: Buffer.byteLength(source),
    freshMs: time("fresh", source),
    localMs: time("local", source, edit(local)),
    structureMs: time("structure", source, change),
    repairMs: time("repair", changed, repair),
  };
}

for (const grammar of grammars) {
  test(`${grammar.name}: fresh parsing, local edits, structural changes and repairs as input grows`, (context) => {
    using runner = createTreeSitter();
    const time = createTimer(runner, grammar);
    const results = sizes.map((size) => {
      const result = measure(time, workload(size));
      context.diagnostic(JSON.stringify(result));
      return result;
    });
    const limitMs =
      results[0].freshMs * maximumDurationMultiplier + scalingSlackMs;
    for (const { bytes, freshMs } of results.slice(1)) {
      assert.ok(
        freshMs <= limitMs,
        `${bytes} bytes: ${freshMs}ms exceeds ${limitMs}ms`,
      );
    }
  });
}
