import {
  identifierContinue,
  identifierLetter,
  identifierStart,
} from "./unicode/characters.js";
import { characterClass } from "./unicode/ranges.js";

function headerBody($, inTry = false) {
  return seq(
    ":",
    field("body", inTry ? alias($._try_suite, $.suite) : $.suite),
  );
}

function identifierPatterns() {
  const start = characterClass(identifierStart);
  const rest = characterClass(identifierContinue);
  const constants = ["False", "None", "True"];
  // Keyword extraction needs the ASCII spellings.
  const complete = [...constants];
  const continuing = [];
  const initials = [];
  let debug;
  for (const name of ["__debug__", ...constants]) {
    let prefix = "";
    for (const letter of name) {
      const expected = identifierLetter(letter, !prefix);
      if (prefix) {
        complete.push(prefix);
        continuing.push(`${prefix}[${rest}--${expected}]`);
      } else initials.push(expected);
      prefix += expected;
    }
    continuing.push(prefix + rest);
    if (name === "__debug__") debug = new RustRegex(prefix);
  }
  continuing.push(`[${start}--[${initials.join("")}]]`);
  return {
    ordinary: new RustRegex(
      `(?:${continuing.join("|")})${rest}*|${complete.join("|")}`,
    ),
    debug,
  };
}

const namePatterns = identifierPatterns();
const debugName = ($) => alias($._debug_identifier, $.identifier);
const readName = ($) => choice($._binding_name, debugName($));
const moduleName = ($) =>
  choice($.dotted_name, alias($._debug_module, $.dotted_name));

function importItem($, ordinary, debug) {
  const rename = seq("as", field("alias", $._binding_name));
  return choice(
    seq(field("name", ordinary), optional(rename)),
    seq(field("name", debug), rename),
  );
}

function separated(item) {
  return seq(item, repeat(seq(",", item)));
}

function commaList(item) {
  return seq(separated(item), optional(","));
}

function twoOrMore(item) {
  return seq(item, repeat1(item));
}

function tupleItems(item) {
  return seq(item, ",", optional(commaList(item)));
}

function unpackingSequence(item, star) {
  const afterStar = commaList(item);
  const fromStar = seq(star, following(afterStar));
  const rest = choice(fromStar, seq(separated(item), following(fromStar)));
  return choice(
    seq(item, ",", optional(rest)),
    seq(star, ",", optional(afterStar)),
  );
}

const delimiters = {
  paren: ["(", ")"],
  bracket: ["[", "]"],
  brace: ["{", "}"],
};

function delimited(name) {
  const [open, close] = delimiters[name];
  return ($, body) =>
    seq(
      alias($[`_open_${name}`], open),
      body,
      alias($[`_close_${name}`], close),
    );
}

const parens = delimited("paren");
const brackets = delimited("bracket");
const braces = delimited("brace");

const binaryOperators = {
  _term: ["*", "@", "/", "//", "%"],
  _sum: ["+", "-"],
  _shift: ["<<", ">>"],
  _bit_and: ["&"],
  _bit_xor: ["^"],
  _bit_or: ["|"],
};
const arithmeticOperators = [...Object.values(binaryOperators).flat(), "**"];
const operationTypes = {
  _or_pair: "boolean_expression",
  _and_pair: "boolean_expression",
  _negation: "unary_expression",
  _unary_factor: "unary_expression",
  _power_pair: "binary_expression",
  ...Object.fromEntries(
    Object.keys(binaryOperators).map((name) => [
      `${name}_pair`,
      "binary_expression",
    ]),
  ),
};

function operation($, rule) {
  return alias($[rule], $[operationTypes[rule]]);
}

function binaryPair(left, operator, right) {
  return seq(
    field("left", left),
    field("operator", operator),
    field("right", right),
  );
}

function binaryLevels() {
  const rules = {};
  let lower = "_factor";
  for (const [name, ops] of Object.entries(binaryOperators)) {
    const operand = lower;
    rules[name] = ($) => choice($[operand], operation($, `${name}_pair`));
    rules[`${name}_pair`] = ($) =>
      binaryPair(
        $[name],
        ops.length === 1 ? ops[0] : choice(...ops),
        $[operand],
      );
    lower = name;
  }
  return rules;
}

function digitGroups($, pattern, name = $.decimal_digits, first = pattern) {
  return seq(
    alias(first, name),
    repeat(seq(alias($._number_separator, "_"), alias(pattern, name))),
  );
}

function basedInteger($, letter, pattern, name) {
  return seq(
    choice(`0${letter}`, `0${letter.toUpperCase()}`),
    optional(alias($._number_separator, "_")),
    digitGroups($, pattern, name),
  );
}

const elsePart = ($) => optional(seq($._line_start, $.else_clause));
const expressionColon = ($) => alias($._expression_colon, ":");

function literal($, prefix, parts) {
  return seq(prefix, $.string_open, repeat(parts), $.string_close);
}

function interpolated($, prefix) {
  return literal(
    $,
    alias(prefix, $.string_prefix),
    choice(
      $.string_content,
      $.escape_sequence,
      $.named_unicode_escape,
      $.escaped_brace,
      $.replacement_field,
    ),
  );
}

function comprehension($, wrap, body) {
  return wrap($, seq(field("body", body), $._clauses));
}

function following(...options) {
  return optional(seq(",", optional(choice(...options))));
}

function signatureRules(typed) {
  const prefix = typed ? "_function" : "_lambda";
  const rule = ($, name) => $[`${prefix}_${name}`];
  const node = ($, name) => alias(rule($, name), $[name]);
  const plain = ($) => node($, "parameter");
  const defaulted = ($) => node($, "default_parameter");
  const name = ($) => field("name", $._binding_name);
  const annotation = ($, starred) =>
    seq(":", field("annotation", starred ? $._star_expression : $._expression));
  const parameter = ($, starred = false) =>
    typed ? seq(name($), optional(annotation($, starred))) : name($);
  return {
    [`${prefix}_parameter`]: ($) => parameter($),
    [`${prefix}_default_parameter`]: ($) =>
      seq(parameter($), "=", field("default", $._expression)),
    [`${prefix}_variadic_parameter`]: ($) => seq("*", parameter($, true)),
    [`${prefix}_variadic_keyword_parameter`]: ($) => seq("**", parameter($)),
    [`${prefix}_star_parameters`]: ($) => {
      const keyword = rule($, "keyword_parameters");
      const mapping = node($, "variadic_keyword_parameter");
      return choice(
        seq(mapping, optional(",")),
        seq("*", ",", keyword),
        seq(
          node($, "variadic_parameter"),
          following(keyword, seq(mapping, optional(","))),
        ),
      );
    },
    [`${prefix}_keyword_parameters`]: ($) =>
      seq(
        choice(plain($), defaulted($)),
        following(
          rule($, "keyword_parameters"),
          seq(node($, "variadic_keyword_parameter"), optional(",")),
        ),
      ),
    [`${prefix}_before_required`]: ($) =>
      seq(
        plain($),
        following(
          rule($, "before_default"),
          rule($, "star_parameters"),
          rule($, "before_required"),
          seq(
            "/",
            following(
              rule($, "after_default"),
              rule($, "star_parameters"),
              rule($, "after_required"),
            ),
          ),
        ),
      ),
    [`${prefix}_before_default`]: ($) =>
      seq(
        defaulted($),
        following(
          rule($, "before_default"),
          rule($, "star_parameters"),
          seq(
            "/",
            following(rule($, "after_default"), rule($, "star_parameters")),
          ),
        ),
      ),
    [`${prefix}_after_required`]: ($) =>
      seq(
        plain($),
        following(
          rule($, "after_default"),
          rule($, "star_parameters"),
          rule($, "after_required"),
        ),
      ),
    [`${prefix}_after_default`]: ($) =>
      seq(
        defaulted($),
        following(rule($, "after_default"), rule($, "star_parameters")),
      ),
    [typed ? "parameters" : "lambda_parameters"]: ($) =>
      choice(
        rule($, "before_required"),
        rule($, "before_default"),
        rule($, "star_parameters"),
      ),
  };
}

function typeParameter($, defaulted) {
  const name = field("name", $._binding_name);
  const value = (expression) =>
    defaulted ? ["=", field("default", expression)] : [];
  return choice(
    seq(
      name,
      optional(seq(":", field("bound", $._expression))),
      ...value($._expression),
    ),
    seq("*", name, ...value($._star_expression)),
    seq("**", name, ...value($._expression)),
  );
}

function patternRules(kind) {
  const rule = ($, name) => $[`_${kind}_${name}`];
  const or = ($) => alias(rule($, "or_pattern"), $.or_pattern);
  return {
    [`_${kind}_or_pattern`]: ($) =>
      seq($._refutable_closed_pattern, "|", rule($, "alternatives")),
    [`_${kind}_as_pattern`]: ($) =>
      seq(
        field("pattern", choice(or($), rule($, "closed_pattern"))),
        "as",
        field("target", $.capture_pattern),
      ),
    [`_${kind}_pattern`]: ($) =>
      choice(
        alias(rule($, "as_pattern"), $.as_pattern),
        or($),
        rule($, "closed_pattern"),
      ),
    [`_${kind}_group_pattern`]: ($) => parens($, rule($, "pattern")),
  };
}

const hardKeywords =
  "False None True and as assert async await break class continue def del elif else except finally for from global if import in is lambda nonlocal not or pass raise return try while with yield".split(
    " ",
  );
const softNames = ($) =>
  ["match", "case", "type", "lazy"].map((name) => alias(name, $.identifier));

export default grammar({
  name: "python",
  word: ($) => $.identifier,
  reserved: {
    global: (_) => hardKeywords,
    capture: (_) => [...hardKeywords, "_"],
  },
  extras: ($) => [$._space, $.comment, $.line_continuation],
  externals: ($) => [
    $._line_start,
    $._indent,
    $._try_suite_start,
    $._dedent,
    $._newline,
    $._space,
    $.line_continuation,
    $._open_paren,
    $._close_paren,
    $._open_bracket,
    $._close_bracket,
    $._open_brace,
    $._close_brace,
    $._decimal_integer_start,
    $._based_integer_start,
    $._float_start,
    $._leading_zero_float_start,
    $._imaginary_start,
    $._number_separator,
    $._fraction_digits,
    $._lower_exponent,
    $._upper_exponent,
    $._lower_imaginary_unit,
    $._upper_imaginary_unit,
    $._number_end,
    $._text_prefix,
    $._bytes_prefix,
    $._format_prefix,
    $._template_prefix,
    $.string_open,
    $.string_close,
    $.string_content,
    $._simple_escape,
    $._octal_escape,
    $._hex_escape,
    $._short_escape,
    $._long_escape,
    $._named_escape_start,
    $._named_escape_open,
    $.unicode_name,
    $._named_escape_close,
    $.escaped_brace,
    $._field_open,
    $._field_close,
    $._conversion_start,
    $._format_colon,
    $._expression_colon,
    $._not_equal_end,
    $._barry_not_equal_end,
    $._lazy_import,
    $._ordinary_module_start,
    $._future_module_start,
    $._future_feature,
    $.format_text,
    $.comment_marker,
    $.comment_content,
    $._comment_end,
    $._recovery,
  ],
  conflicts: ($) => [
    [$._docstring_parts, $.concatenated_string],
    [$._future_preamble],
    [$._docstring, $._strings],
    [$.if_statement],
    [$._atom, $._single_target, $._target],
    [$._primary, $._single_target, $._target],
    [$._primary, $._target],
    [$._atom, $._target],
    [$.for_statement],
    [$.try_statement],
    [$.while_statement],
    [$.list, $.deletion_group],
    [$.tuple, $.deletion_group],
    [$._named_expression, $.with_item],
    [$._primary, $._delete_target],
    [$._atom, $._delete_target],
    [$._binding_name, $._match_start],
    [$._mapping_arguments],
    [$._keyword_arguments],
    [$.list, $.list_target],
    [$.tuple, $.tuple_target],
  ],
  rules: {
    file: ($) => seq(optional($._future_preamble), repeat($._line)),
    _future_preamble: ($) => {
      const between = choice(
        ";",
        seq(optional(";"), $._newline, $._line_start),
      );
      const statement = alias($._future_statement, $.from_import_statement);
      return seq(
        $._line_start,
        optional(seq(alias($._docstring, $.expression_statement), between)),
        statement,
        repeat(seq(between, statement)),
        repeat(seq(";", $._simple)),
        optional(";"),
        $._newline,
      );
    },
    _docstring: ($) =>
      choice(
        $.string_literal,
        alias($._docstring_parts, $.concatenated_string),
        alias($._grouped_docstring, $.parenthesized_expression),
      ),
    _docstring_parts: ($) => twoOrMore($.string_literal),
    _grouped_docstring: ($) => parens($, $._docstring),
    _line: ($) => seq($._line_start, $._statement),
    _simple_line: ($) =>
      seq($._simple, repeat(seq(";", $._simple)), optional(";"), $._newline),
    expression_statement: ($) => $._expressions,
    pass_statement: (_) => "pass",
    assignment: ($) =>
      seq(repeat1(seq(field("target", $._targets), "=")), $._assignment_value),
    _assignment_value: ($) =>
      field("value", choice($._expressions, $.yield_expression)),
    if_statement: ($) =>
      seq(
        "if",
        $._condition_header,
        field("body", $.suite),
        repeat(seq($._line_start, $.elif_clause)),
        elsePart($),
      ),
    elif_clause: ($) =>
      seq("elif", $._condition_header, field("body", $.suite)),
    _condition_header: ($) => seq(field("condition", $._named_expression), ":"),
    else_clause: ($) => seq("else", headerBody($)),
    suite: ($) =>
      choice($._simple_line, seq($._newline, $._indent, $._suite_statements)),
    _try_suite: ($) =>
      choice(
        seq($._try_suite_start, $._simple_line),
        seq($._newline, $._try_suite_start, $._suite_statements),
      ),
    _suite_statements: ($) => seq($._statement, repeat($._line), $._dedent),
    parenthesized_expression: ($) =>
      parens($, choice($._named_expression, $.yield_expression)),
    _binding_name: ($) =>
      choice($.identifier, alias("_", $.identifier), ...softNames($)),
    _capture_name: ($) =>
      choice(reserved("capture", $.identifier), ...softNames($)),
    _expression: ($) =>
      choice($._or, $.conditional_expression, $.lambda_expression),
    _named_expression: ($) => choice($.assignment_expression, $._expression),
    assignment_expression: ($) =>
      seq(
        field("target", $._binding_name),
        ":=",
        field("value", $._expression),
      ),
    conditional_expression: ($) =>
      seq(
        field("consequence", $._or),
        "if",
        field("condition", $._or),
        "else",
        field("alternative", $._expression),
      ),
    lambda_expression: ($) =>
      seq(
        "lambda",
        optional(field("parameters", $.lambda_parameters)),
        expressionColon($),
        field("body", $._expression),
      ),

    _or: ($) => choice($._and, operation($, "_or_pair")),
    _or_pair: ($) => binaryPair($._or, "or", $._and),
    _and: ($) => choice($._not, operation($, "_and_pair")),
    _and_pair: ($) => binaryPair($._and, "and", $._not),
    _not: ($) => choice(operation($, "_negation"), $.comparison, $._bit_or),
    _negation: ($) => seq(field("operator", "not"), field("operand", $._not)),
    comparison: ($) =>
      seq(
        field("left", $._bit_or),
        repeat1(
          seq(
            field(
              "operator",
              choice(
                "==",
                seq("!=", $._not_equal_end),
                seq("<>", $._barry_not_equal_end),
                "<",
                "<=",
                ">",
                ">=",
                "in",
                "is",
                seq("is", "not"),
                seq("not", "in"),
              ),
            ),
            field("right", $._bit_or),
          ),
        ),
      ),
    ...binaryLevels(),
    _factor: ($) => choice(operation($, "_unary_factor"), $._power),
    _unary_factor: ($) =>
      seq(
        field("operator", choice("+", "-", "~")),
        field("operand", $._factor),
      ),
    _power: ($) => choice(operation($, "_power_pair"), $._await_primary),
    _power_pair: ($) => binaryPair($._await_primary, "**", $._factor),
    _await_primary: ($) => choice($._primary, $.await_expression),
    await_expression: ($) => seq("await", field("operand", $._primary)),
    _primary: ($) =>
      choice(
        $._atom,
        $.attribute,
        alias($._debug_attribute, $.attribute),
        $.call,
        $.subscript,
      ),
    _debug_attribute: ($) =>
      seq(field("object", $._primary), ".", field("name", debugName($))),
    attribute: ($) =>
      seq(field("object", $._primary), ".", field("name", $._binding_name)),
    call: ($) =>
      seq(
        field("function", $._primary),
        field("arguments", choice($.argument_list, $.generator_expression)),
      ),
    argument_list: ($) => parens($, optional($._arguments)),
    _arguments: ($) =>
      choice(
        seq(
          separated(choice($._named_expression, $.starred_argument)),
          optional(seq(",", $._keyword_arguments)),
          optional(","),
        ),
        seq($._keyword_arguments, optional(",")),
      ),
    _keyword_arguments: ($) =>
      choice(
        seq(
          $.keyword_argument,
          repeat(seq(",", choice($.keyword_argument, $.starred_argument))),
          optional(seq(",", $._mapping_arguments)),
        ),
        $._mapping_arguments,
      ),
    _mapping_arguments: ($) =>
      seq(
        $.mapping_argument,
        repeat(seq(",", choice($.keyword_argument, $.mapping_argument))),
      ),
    keyword_argument: ($) =>
      seq(field("name", $._binding_name), "=", field("value", $._expression)),
    starred_argument: ($) => seq("*", $._expression),
    mapping_argument: ($) => seq("**", $._expression),
    subscript: ($) =>
      seq(
        field("object", $._primary),
        brackets(
          $,
          commaList(
            choice(
              $.slice,
              $._named_expression,
              alias($._unpacked_expression, $.starred_expression),
            ),
          ),
        ),
      ),
    slice: ($) =>
      seq(
        optional(field("start", $._expression)),
        expressionColon($),
        optional(field("stop", $._expression)),
        optional(
          seq(expressionColon($), optional(field("step", $._expression))),
        ),
      ),

    _atom: ($) =>
      choice(
        readName($),
        $.parenthesized_expression,
        $.tuple,
        $.list,
        $.integer,
        $.float,
        $.imaginary,
        $._strings,
        $.boolean,
        $.none,
        $.ellipsis,
        $.set,
        $.dictionary,
        $.generator_expression,
        $.list_comprehension,
        $.set_comprehension,
        $.dictionary_comprehension,
      ),
    boolean: (_) => choice("True", "False"),
    none: (_) => "None",
    ellipsis: (_) => "...",
    integer: ($) =>
      choice(
        seq($._decimal_integer_start, $._digitpart, $._number_end),
        seq(
          $._based_integer_start,
          choice(
            basedInteger($, "b", /[01]+/, $.binary_digits),
            basedInteger($, "o", /[0-7]+/, $.octal_digits),
            basedInteger($, "x", /[0-9a-fA-F]+/, $.hex_digits),
          ),
          $._number_end,
        ),
      ),
    float: ($) =>
      seq(
        choice(
          seq($._float_start, $._float_body),
          seq($._leading_zero_float_start, $._digitpart),
        ),
        $._number_end,
      ),
    imaginary: ($) =>
      seq(
        $._imaginary_start,
        choice($._digitpart, $._float_body),
        choice(
          alias($._lower_imaginary_unit, "j"),
          alias($._upper_imaginary_unit, "J"),
        ),
        $._number_end,
      ),
    _digitpart: ($) => digitGroups($, /[0-9]+/),
    _float_body: ($) => {
      const fractionDigits = digitGroups(
        $,
        /[0-9]+/,
        $.decimal_digits,
        $._fraction_digits,
      );
      return choice(
        seq($._digitpart, $.exponent_part),
        seq(
          $._digitpart,
          ".",
          optional(fractionDigits),
          optional($.exponent_part),
        ),
        seq(".", fractionDigits, optional($.exponent_part)),
      );
    },
    exponent_part: ($) =>
      seq(
        choice(alias($._lower_exponent, "e"), alias($._upper_exponent, "E")),
        optional(choice("+", "-")),
        $._digitpart,
      ),
    identifier: (_) => namePatterns.ordinary,
    _debug_identifier: (_) => namePatterns.debug,
    _star_named_expression: ($) =>
      choice($.starred_expression, $._named_expression),
    _star_expression: ($) => choice($.starred_expression, $._expression),
    starred_expression: ($) => seq("*", $._bit_or),
    _unpacked_expression: ($) => seq("*", $._expression),
    _expressions: ($) => choice($._expression, $.expression_list),
    expression_list: ($) => tupleItems($._star_expression),
    _tuple_items: ($) => tupleItems($._star_named_expression),
    tuple: ($) => parens($, optional($._tuple_items)),
    list: ($) => brackets($, optional(commaList($._star_named_expression))),
    set: ($) => braces($, choice($._star_named_expression, $._tuple_items)),
    dictionary: ($) =>
      braces(
        $,
        optional(commaList(choice($.dictionary_pair, $.dictionary_unpacking))),
      ),
    dictionary_pair: ($) =>
      seq(
        field("key", $._expression),
        expressionColon($),
        field("value", $._expression),
      ),
    dictionary_unpacking: ($) => seq("**", $._bit_or),
    list_comprehension: ($) =>
      comprehension($, brackets, $._star_named_expression),
    set_comprehension: ($) =>
      comprehension($, braces, $._star_named_expression),
    dictionary_comprehension: ($) =>
      comprehension(
        $,
        braces,
        choice(
          $.dictionary_pair,
          alias($._comprehension_unpacking, $.dictionary_unpacking),
        ),
      ),
    generator_expression: ($) =>
      comprehension(
        $,
        parens,
        choice(
          $._named_expression,
          alias($._unpacked_expression, $.starred_expression),
        ),
      ),
    _comprehension_unpacking: ($) => seq("**", $._expression),
    _clauses: ($) => repeat1(seq($.for_clause, repeat($.if_clause))),
    for_clause: ($) =>
      seq(
        optional("async"),
        "for",
        $._for_target,
        "in",
        field("iterable", $._or),
      ),
    if_clause: ($) => seq("if", field("condition", $._or)),

    _single_target: ($) =>
      choice(
        $._binding_name,
        $.attribute,
        $.subscript,
        alias($._grouped_single_target, $.parenthesized_target),
      ),
    _grouped_single_target: ($) => parens($, $._single_target),
    parenthesized_target: ($) => parens($, $._target),
    _target: ($) =>
      choice(
        $._binding_name,
        $.attribute,
        $.subscript,
        $.parenthesized_target,
        $.list_target,
        $.tuple_target,
      ),
    starred_target: ($) => seq("*", $._target),
    _target_sequence: ($) => unpackingSequence($._target, $.starred_target),
    list_target: ($) =>
      brackets(
        $,
        optional(choice($._target, $.starred_target, $._target_sequence)),
      ),
    tuple_target: ($) => parens($, optional($._target_sequence)),
    _targets: ($) => choice($._target, $.target_list),
    _for_target: ($) => field("target", $._targets),
    target_list: ($) => $._target_sequence,
    yield_expression: ($) =>
      seq(
        "yield",
        optional(choice(seq("from", $._expression), $._expressions)),
      ),
    _statement: ($) => choice($._simple_line, $._compound),
    _compound: ($) =>
      choice(
        $.if_statement,
        $.while_statement,
        $.for_statement,
        $.with_statement,
        $.try_statement,
        $.function_definition,
        $.class_definition,
        $.decorated_definition,
        $.match_statement,
      ),
    _simple: ($) =>
      choice(
        $.assignment,
        $.annotated_assignment,
        $.augmented_assignment,
        $.expression_statement,
        $.pass_statement,
        $.break_statement,
        $.continue_statement,
        $.return_statement,
        $.yield_statement,
        $.raise_statement,
        $.assert_statement,
        $.delete_statement,
        $.global_statement,
        $.nonlocal_statement,
        $.import_statement,
        $.from_import_statement,
        $.type_alias_statement,
      ),
    annotated_assignment: ($) =>
      seq(
        field("target", $._single_target),
        ":",
        field("annotation", $._expression),
        optional(seq("=", $._assignment_value)),
      ),
    augmented_assignment: ($) =>
      seq(
        field("target", $._single_target),
        field(
          "operator",
          choice(...arithmeticOperators.map((operator) => `${operator}=`)),
        ),
        $._assignment_value,
      ),
    break_statement: (_) => "break",
    continue_statement: (_) => "continue",
    return_statement: ($) =>
      seq("return", optional(field("value", $._expressions))),
    yield_statement: ($) => $.yield_expression,
    raise_statement: ($) =>
      seq(
        "raise",
        optional(
          seq(
            field("exception", $._expression),
            optional(seq("from", field("cause", $._expression))),
          ),
        ),
      ),
    assert_statement: ($) =>
      seq(
        "assert",
        field("condition", $._expression),
        optional(seq(",", field("message", $._expression))),
      ),
    delete_statement: ($) => seq("del", commaList($._delete_target)),
    _delete_target: ($) =>
      choice($._binding_name, $.attribute, $.subscript, $.deletion_group),
    deletion_group: ($) => {
      const targets = optional(commaList($._delete_target));
      return choice(parens($, targets), brackets($, targets));
    },
    global_statement: ($) => seq("global", separated(readName($))),
    nonlocal_statement: ($) => seq("nonlocal", separated(readName($))),
    dotted_name: ($) => seq($._binding_name, repeat(seq(".", readName($)))),
    _debug_module: ($) => seq(debugName($), repeat(seq(".", readName($)))),
    import_item: ($) =>
      importItem($, $.dotted_name, alias($._debug_module, $.dotted_name)),
    from_import_item: ($) => importItem($, $._binding_name, debugName($)),
    import_statement: ($) =>
      seq(optional($._import_modifier), "import", separated($.import_item)),
    from_import_statement: ($) =>
      seq(
        optional($._import_modifier),
        "from",
        $._ordinary_module_start,
        field("module", choice(moduleName($), $.relative_module)),
        "import",
        choice(
          "*",
          separated($.from_import_item),
          parens($, commaList($.from_import_item)),
        ),
      ),
    _future_statement: ($) => {
      const item = alias($._future_item, $.from_import_item);
      return seq(
        "from",
        $._future_module_start,
        field("module", $.dotted_name),
        "import",
        choice(separated(item), parens($, commaList(item))),
      );
    },
    _future_item: ($) =>
      seq(
        field("name", alias($._future_feature, $.identifier)),
        optional(seq("as", field("alias", $._binding_name))),
      ),
    _import_modifier: ($) => alias($._lazy_import, "lazy"),
    relative_module: ($) =>
      seq(repeat1(choice(".", "...")), optional(moduleName($))),
    type_alias_statement: ($) =>
      seq(
        "type",
        field("name", $._binding_name),
        optional($.type_parameters),
        "=",
        field("value", $._expression),
      ),
    type_parameters: ($) => {
      const required = alias($._type_parameter, $.type_parameter);
      const defaulted = alias($._default_type_parameter, $.type_parameter);
      return brackets(
        $,
        choice(
          seq(separated(required), following(commaList(defaulted))),
          commaList(defaulted),
        ),
      );
    },
    _type_parameter: ($) => typeParameter($, false),
    _default_type_parameter: ($) => typeParameter($, true),
    while_statement: ($) =>
      seq("while", $._condition_header, field("body", $.suite), elsePart($)),
    for_statement: ($) =>
      seq(
        optional("async"),
        "for",
        $._for_target,
        "in",
        field("iterable", $._expressions),
        headerBody($),
        elsePart($),
      ),
    with_statement: ($) =>
      seq(
        optional("async"),
        "with",
        choice(
          prec.dynamic(1, parens($, commaList($.with_item))),
          separated($.with_item),
        ),
        headerBody($),
      ),
    with_item: ($) =>
      seq(
        field("value", $._expression),
        optional(seq("as", field("target", $._target))),
      ),
    try_statement: ($) =>
      seq(
        "try",
        headerBody($, true),
        choice(
          seq($._line_start, $.finally_clause),
          seq(
            choice(
              seq(
                repeat1(seq($._line_start, $.except_clause)),
                optional(seq($._line_start, $.default_except_clause)),
              ),
              seq($._line_start, $.default_except_clause),
              repeat1(seq($._line_start, $.except_group_clause)),
            ),
            optional(
              seq($._line_start, alias($._try_else_clause, $.else_clause)),
            ),
            optional(seq($._line_start, $.finally_clause)),
          ),
        ),
      ),
    finally_clause: ($) => seq("finally", headerBody($, true)),
    _try_else_clause: ($) => seq("else", headerBody($, true)),
    default_except_clause: ($) => seq("except", headerBody($, true)),
    except_clause: ($) => seq("except", $._exception_spec, headerBody($, true)),
    except_group_clause: ($) =>
      seq("except", "*", $._exception_spec, headerBody($, true)),
    _exception_spec: ($) =>
      choice(
        commaList(field("type", $._expression)),
        seq(field("type", $._expression), "as", field("name", $._binding_name)),
      ),
    function_definition: ($) => seq($._function_header, field("body", $.suite)),
    _function_header: ($) =>
      seq(
        optional("async"),
        "def",
        field("name", $._binding_name),
        optional($.type_parameters),
        parens($, optional(field("parameters", $.parameters))),
        optional($._return_annotation),
        ":",
      ),
    _return_annotation: ($) => seq("->", field("return_type", $._expression)),
    class_definition: ($) =>
      seq(
        "class",
        field("name", $._binding_name),
        optional($.type_parameters),
        optional(field("bases", $.argument_list)),
        headerBody($),
      ),
    decorated_definition: ($) =>
      seq(
        repeat1(seq($.decorator, $._newline, $._line_start)),
        field("definition", choice($.function_definition, $.class_definition)),
      ),
    decorator: ($) => seq("@", $._named_expression),
    match_statement: ($) => seq($._match_start, $._case_list, $._dedent),
    _match_start: ($) =>
      seq(
        "match",
        field("subject", choice($._named_expression, $.subject_list)),
        ":",
        $._newline,
        $._indent,
      ),
    _case_list: ($) => {
      const refutable = alias($._refutable_case, $.case_clause);
      const irrefutable = alias($._irrefutable_case, $.case_clause);
      return choice(
        irrefutable,
        seq(
          refutable,
          repeat(seq($._line_start, refutable)),
          optional(seq($._line_start, irrefutable)),
        ),
      );
    },
    subject_list: ($) => $._tuple_items,
    _refutable_case: ($) =>
      seq(
        "case",
        choice(
          seq(
            field(
              "pattern",
              choice($._refutable_pattern, $.open_sequence_pattern),
            ),
            optional($._guard),
          ),
          seq(field("pattern", $._irrefutable_pattern), $._guard),
        ),
        headerBody($),
      ),
    _irrefutable_case: ($) =>
      seq("case", field("pattern", $._irrefutable_pattern), headerBody($)),
    _guard: ($) => seq("if", field("guard", $._named_expression)),
    _refutable_closed_pattern: ($) =>
      choice(
        $.literal_pattern,
        $.value_pattern,
        $.class_pattern,
        alias($._refutable_group_pattern, $.group_pattern),
        $.sequence_pattern,
        $.mapping_pattern,
      ),
    _irrefutable_closed_pattern: ($) =>
      choice(
        $.capture_pattern,
        $.wildcard_pattern,
        alias($._irrefutable_group_pattern, $.group_pattern),
      ),
    _refutable_alternatives: ($) =>
      seq(
        $._refutable_closed_pattern,
        optional(seq("|", $._refutable_alternatives)),
      ),
    _irrefutable_alternatives: ($) =>
      choice(
        $._irrefutable_closed_pattern,
        seq($._refutable_closed_pattern, "|", $._irrefutable_alternatives),
      ),
    ...patternRules("refutable"),
    ...patternRules("irrefutable"),
    _pattern: ($) => choice($._refutable_pattern, $._irrefutable_pattern),
    capture_pattern: ($) => $._capture_name,
    wildcard_pattern: (_) => "_",
    literal_pattern: ($) =>
      choice(
        $.boolean,
        $.none,
        $.string_literal,
        $.bytes_literal,
        $.pattern_strings,
        seq(
          optional(choice("+", "-")),
          choice($.integer, $.float, $.imaginary),
        ),
        seq(
          optional(choice("+", "-")),
          choice($.integer, $.float),
          choice("+", "-"),
          $.imaginary,
        ),
      ),
    pattern_strings: ($) =>
      choice(twoOrMore($.string_literal), twoOrMore($.bytes_literal)),
    value_pattern: ($) =>
      seq(
        choice($._capture_name, debugName($)),
        repeat1(seq(".", readName($))),
      ),
    _key_attribute: ($) => seq(readName($), repeat1(seq(".", readName($)))),
    star_pattern: ($) =>
      seq("*", choice($.capture_pattern, $.wildcard_pattern)),
    _pattern_sequence: ($) => unpackingSequence($._pattern, $.star_pattern),
    open_sequence_pattern: ($) => $._pattern_sequence,
    sequence_pattern: ($) =>
      choice(
        parens($, optional($.open_sequence_pattern)),
        brackets(
          $,
          optional(choice($._pattern, $.star_pattern, $._pattern_sequence)),
        ),
      ),
    mapping_pattern: ($) =>
      braces(
        $,
        optional(
          seq(
            choice(
              seq(separated($.key_pattern), optional(seq(",", $.rest_pattern))),
              $.rest_pattern,
            ),
            optional(","),
          ),
        ),
      ),
    key_pattern: ($) =>
      seq(
        field(
          "key",
          choice($.literal_pattern, alias($._key_attribute, $.value_pattern)),
        ),
        ":",
        field("pattern", $._pattern),
      ),
    rest_pattern: ($) => seq("**", $.capture_pattern),
    class_pattern: ($) => {
      const keywords = separated($.keyword_pattern);
      return seq(
        field("class", choice($._capture_name, debugName($), $.value_pattern)),
        parens(
          $,
          optional(
            seq(
              choice(
                seq(separated($._pattern), optional(seq(",", keywords))),
                keywords,
              ),
              optional(","),
            ),
          ),
        ),
      );
    },
    keyword_pattern: ($) =>
      seq(field("name", $._binding_name), "=", field("pattern", $._pattern)),
    _strings: ($) =>
      choice(
        $.string_literal,
        $.formatted_string,
        $.template_string,
        $.bytes_literal,
        $.concatenated_string,
      ),
    concatenated_string: ($) =>
      choice(
        twoOrMore(choice($.string_literal, $.formatted_string)),
        twoOrMore($.bytes_literal),
        twoOrMore($.template_string),
      ),
    string_literal: ($) =>
      literal(
        $,
        optional(alias($._text_prefix, $.string_prefix)),
        choice($.string_content, $.escape_sequence, $.named_unicode_escape),
      ),
    bytes_literal: ($) =>
      literal(
        $,
        alias($._bytes_prefix, $.string_prefix),
        choice($.string_content, $.escape_sequence),
      ),
    formatted_string: ($) => interpolated($, $._format_prefix),
    template_string: ($) => interpolated($, $._template_prefix),
    escape_sequence: ($) =>
      choice(
        $._simple_escape,
        numericEscape($, $._octal_escape, "\\", /[0-7]{1,3}/),
        numericEscape($, $._hex_escape, "\\x", /[0-9a-fA-F]{2}/),
        numericEscape($, $._short_escape, "\\u", /[0-9a-fA-F]{4}/),
        numericEscape($, $._long_escape, "\\U", /[0-9a-fA-F]{8}/),
      ),
    named_unicode_escape: ($) =>
      seq(
        alias($._named_escape_start, "\\N"),
        alias($._named_escape_open, "{"),
        field("name", $.unicode_name),
        alias($._named_escape_close, "}"),
      ),
    replacement_field: ($) =>
      seq(
        alias($._field_open, "{"),
        field("value", choice($._expressions, $.yield_expression)),
        optional("="),
        optional($.conversion),
        optional($.format_spec),
        alias($._field_close, "}"),
      ),
    conversion: ($) =>
      seq(
        alias($._conversion_start, "!"),
        field("name", alias(token.immediate(/[sra]/), $.conversion_name)),
      ),
    format_spec: ($) =>
      seq(
        alias($._format_colon, ":"),
        repeat(
          choice(
            $.format_text,
            $.escape_sequence,
            $.named_unicode_escape,
            $.escaped_brace,
            $.replacement_field,
          ),
        ),
      ),
    ...signatureRules(true),
    ...signatureRules(false),
    comment: ($) =>
      seq($.comment_marker, optional($.comment_content), $._comment_end),
  },
});

function numericEscape($, start, marker, digits) {
  return seq(
    alias(start, marker),
    field("digits", alias(token.immediate(digits), $.escape_digits)),
  );
}
