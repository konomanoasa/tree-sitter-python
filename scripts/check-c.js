import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import {
  configureClangd,
  diagnosticTimeoutMs,
  llvmCommands,
  run,
} from "./configure-clangd.js";
import { root, tokenName } from "./tree-sitter.js";

const warnings = ["-Wall", "-Wextra", "-Werror", "-pedantic"];
const scanner = "src/scanner.c";
const contract = "test/scanner.test.c";
const sources = [
  "bindings/c/tree_sitter/tree-sitter-python.h",
  "bindings/go/scanner.c",
  "bindings/node/binding.cc",
  "bindings/python/binding.c",
  "bindings/swift/python.h",
  scanner,
  "test/c/bindings.test.c",
  contract,
];

function versionMajor(command) {
  const version = run(command, ["--version"], { stdio: "pipe" }).stdout;
  const match = version.match(/version ([0-9]+)/);
  if (match === null)
    throw new Error(`Cannot determine the version of ${command}.`);
  return Number(match[1]);
}

function checkExternalTokenOrder(clang, directory) {
  const grammar = JSON.parse(
    readFileSync(join(root, "src/grammar.json"), "utf8"),
  );
  const assertions = grammar.externals.map(
    (external, index) =>
      `typedef char external_${index}[${tokenName(external)} == ${index} ? 1 : -1];`,
  );
  assertions.push(
    `typedef char external_count[TOKEN_COUNT == ${grammar.externals.length} ? 1 : -1];`,
  );
  const path = join(directory, "token-order.c");
  writeFileSync(path, ['#include "tokens.h"', ...assertions, ""].join("\n"));
  for (const standard of ["c99", "c17"])
    run(clang, [
      `-std=${standard}`,
      ...warnings,
      "-Isrc",
      "-fsyntax-only",
      path,
    ]);
}

function checkAllocatorSymbols(clang, directory) {
  const object = join(directory, "scanner.o");
  run(clang, [
    "-std=c17",
    ...warnings,
    "-DTREE_SITTER_REUSE_ALLOCATOR",
    "-c",
    scanner,
    "-o",
    object,
  ]);
  const output = run("nm", ["-u", object], { stdio: "pipe" }).stdout;
  const symbols = new Set(
    output
      .trim()
      .split("\n")
      .map((line) => line.trim().split(/ +/).at(-1)?.replace(/^_/, "")),
  );
  const allocators = ["malloc", "calloc", "realloc", "free"];
  if (
    allocators.some((name) => symbols.has(name)) ||
    !allocators.some((name) => symbols.has(`ts_current_${name}`))
  )
    throw new Error("Scanner must use the Tree-sitter allocator.");
}

function main(args) {
  if (
    args.length > 1 ||
    (args.length === 1 &&
      !["--write", "--test", "--sanitize"].includes(args[0]))
  ) {
    throw new Error(
      "Usage: node scripts/check-c.js [--write | --test | --sanitize]",
    );
  }
  const [mode] = args;
  const testing = ["--test", "--sanitize"].includes(args[0]);
  const { clang, clangd, clangFormat } = llvmCommands(testing);
  if (
    !testing &&
    new Set([clang, clangd, clangFormat].map(versionMajor)).size !== 1
  )
    throw new Error(
      "clang, clangd, and clang-format must use the same LLVM major version.",
    );
  if (mode === "--write") {
    run(clangFormat, ["-i", ...sources]);
    return;
  }
  const directory = mkdtempSync(join(tmpdir(), "python-scanner-"));
  try {
    if (!mode) {
      configureClangd(clang);
      for (const source of sources) {
        run(clangd, ["--log=error", "--tweaks=", `--check=${source}`], {
          timeout: diagnosticTimeoutMs,
        });
      }
      checkAllocatorSymbols(clang, directory);
      run(clangFormat, ["--dry-run", "--Werror", ...sources]);
      return;
    }
    checkExternalTokenOrder(clang, directory);
    const sanitizer =
      mode === "--sanitize"
        ? [
            "-O1",
            "-g",
            "-fsanitize=address,undefined",
            "-fno-omit-frame-pointer",
            "-fno-sanitize-recover=all",
          ]
        : [];
    const binary = join(
      directory,
      process.platform === "win32" ? "scanner.exe" : "scanner",
    );
    for (const standard of ["c99", "c17"])
      for (const allocator of [[], ["-DTREE_SITTER_REUSE_ALLOCATOR"]]) {
        run(clang, [
          `-std=${standard}`,
          ...warnings,
          ...sanitizer,
          ...allocator,
          contract,
          "-o",
          binary,
        ]);
        run(binary, []);
      }
  } finally {
    rmSync(directory, { recursive: true, force: true });
  }
}

if (import.meta.main) {
  try {
    main(process.argv.slice(2));
  } catch (error) {
    console.error(error instanceof Error ? error.message : String(error));
    process.exitCode = 1;
  }
}
