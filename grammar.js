import { identifierContinue, identifierStart } from "./unicode/identifiers.js";
import { characterClass } from "./unicode/ranges.js";

const both = (id, reason) =>
  ["invalid", "incomplete"].map((kind) => [
    `_${kind}_${id}`,
    `${kind}_syntax`,
    reason,
  ]);

const tokenDefinitions = [
  ...[
    "assignment_value",
    "close_paren",
    "string_close",
    "field_close",
    "field_value",
  ].flatMap((part) => both(part, `missing_${part}`)),
  ...both("escape", "invalid_escape"),
  ["_stray_brace", "invalid_syntax", "unexpected_close_brace"],
  ["_non_ascii", "invalid_syntax", "non_ascii_byte"],
  ["_nul", "invalid_syntax", "invalid_character"],
  ["_encoding", "invalid_syntax", "invalid_encoding"],
  ...[
    "close_bracket",
    "close_brace",
    "operand",
    "condition",
    "colon",
    "suite",
  ].flatMap((part) => both(part, `missing_${part}`)),
  ["_unexpected_indent", "invalid_syntax", "unexpected_indentation"],
  ["_case_excess", "invalid_syntax", "unexpected_indentation"],
  ["_case_empty_body", "invalid_syntax", "missing_suite"],
  ["_bad_dedent", "invalid_syntax", "inconsistent_dedent"],
  ["_tab_indent", "invalid_syntax", "ambiguous_indentation"],
  ...both("digits", "missing_digits"),
  ...both("conversion_name", "missing_conversion_name"),
  ["_bad_base_digits", "invalid_syntax", "invalid_base_digit"],
];

const definitions = [
  ...tokenDefinitions,
  ...both("named_escape", "invalid_escape"),
  ["_unassignable", "invalid_syntax", "invalid_assignment_target"],
  ["_extra_target", "invalid_syntax", "multiple_starred_targets"],
  ["_extra_pattern", "invalid_syntax", "multiple_star_patterns"],
  ["_field_lambda", "invalid_syntax", "unparenthesized_lambda"],
  ["_lazy_modifier", "invalid_syntax", "invalid_lazy_import"],
];

const issueTokens = ($) => tokenDefinitions.map(([id]) => $[id]);
const issueRules = Object.fromEntries(
  definitions.flatMap(([id, outcome, reason]) => [
    [`${id}_reason`, ($) => alias($[id], $[reason])],
    [`${id}_outcome`, ($) => alias($[`${id}_reason`], $[outcome])],
    [`${id}_issue`, ($) => alias($[`${id}_outcome`], $.syntax_issue)],
  ]),
);

function issue($, id) {
  return field("issue", $[`_${id}_issue`]);
}

function missing($, part) {
  return choice(issue($, `invalid_${part}`), issue($, `incomplete_${part}`));
}

function required($, key, rule, part) {
  return choice(field(key, rule), missing($, part));
}

function requiredAfterSourceIssues($, absent, item) {
  return choice(
    item,
    absent,
    prec.right(seq(repeat1($._source_issue), optional(item))),
  );
}

function assignmentValue($, value) {
  return requiredAfterSourceIssues(
    $,
    missing($, "assignment_value"),
    field("value", value),
  );
}

function bodyOrMissing($, body) {
  return choice(
    body,
    missing($, "suite"),
    seq($._newline, missing($, "suite")),
  );
}

const clauseSuites = [
  "if",
  "loop",
  "try",
  "except",
  "except_group",
  "default_except",
  "try_else",
];

function suite($, clauseStart, ...prefix) {
  return choice(
    clauseStart ? seq(clauseStart, $._simple_line) : $._simple_line,
    seq(
      $._newline,
      ...prefix,
      choice(clauseStart ?? $._indent, issue($, "tab_indent")),
      $._suite_statements,
    ),
  );
}

function headerBody($, body = $.suite) {
  return seq(
    choice(":", missing($, "colon")),
    bodyOrMissing($, field("body", body)),
  );
}

const namePattern = new RegExp(
  `${characterClass(identifierStart)}${characterClass(identifierContinue)}*`,
  "u",
);

function separated(item) {
  return seq(item, repeat(seq(",", item)));
}

function commaList(item) {
  return seq(separated(item), optional(","));
}

function tupleItems(item) {
  return seq(item, choice(",", seq(repeat1(seq(",", item)), optional(","))));
}

function damagedSequence(item, damaged, requireComma) {
  const rest = commaList(choice(item, damaged));
  return choice(
    seq(damaged, requireComma ? seq(",", optional(rest)) : following(rest)),
    seq(separated(item), ",", damaged, following(rest)),
  );
}

function unpackingSequence(item, star, extraStar) {
  const afterStar = commaList(choice(item, extraStar));
  const fromStar = seq(star, optional(seq(",", optional(afterStar))));
  const rest = choice(
    fromStar,
    seq(separated(item), optional(seq(",", optional(fromStar)))),
  );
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
  const [, close] = delimiters[name];
  const closing = `close_${name}`;
  return ($, body) =>
    seq(
      $[`_${name}_start`],
      body,
      choice(alias($[`_${closing}`], close), missing($, closing)),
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

function binaryPair($, left, operator, right) {
  return seq(
    field("left", left),
    field("operator", operator),
    required($, "right", right, "operand"),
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
        $,
        $[name],
        ops.length === 1 ? ops[0] : choice(...ops),
        $[operand],
      );
    lower = name;
  }
  return rules;
}

function nonTargetAtom($) {
  return choice(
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
  );
}

const digits = /[0-9](_?[0-9])*/;
const exponent = seq(/[eE]/, optional(choice("+", "-")), digits);
const fraction = seq(optional(digits), ".", digits);
const decimalMantissa = choice(seq(digits, "."), fraction);
const mantissa = choice(digits, decimalMantissa);
const exponentFloat = seq(mantissa, exponent);

function digitGroups($, pattern, name = $.decimal_digits, first = pattern) {
  return seq(
    alias(first, name),
    repeat(seq(alias($._number_separator, "_"), alias(pattern, name))),
  );
}

function basedInteger($, letter, digits, name) {
  return seq(
    choice(`0${letter}`, `0${letter.toUpperCase()}`),
    optional(alias($._number_separator, "_")),
    digitGroups($, digits, name),
  );
}

// One additional recovery outweighs both local preferences for a conversion
// name and for leaving an ambiguous quote to the outer string.
const fieldFaultPrecedence = -3;

function conversionPart($, group = $._conversion_group) {
  return choice(
    reserved("conversion", $.identifier),
    $._conversion_number,
    token(
      prec(
        -1,
        choice(
          seq(
            choice(...arithmeticOperators, "=", "!", "<", ">"),
            optional("="),
          ),
          "...",
          "->",
          new RustRegex(`[^[:cntrl:] #:'"}]`),
        ),
      ),
    ),
    $._quoted_conversion,
    group,
  );
}

function conversionGroup($, balanced) {
  const parts = (group) => choice(conversionPart($, group), $._source_issue);
  const colon = choice(expressionColon($), ":=");
  const contents = repeat(choice(parts($._balanced_conversion_group), colon));
  return choice(
    ...Object.entries(delimiters).map(([name, [left, right]]) => {
      const open = alias($[`_open_${name}`], left);
      const close = alias($[`_close_${name}`], right);
      if (balanced) return seq(open, contents, close);
      const boundary = $[`_conversion_${name}_boundary`];
      const suffix = seq(colon, contents, close);
      return seq(
        open,
        repeat(parts($._conversion_group)),
        choice(
          prec.dynamic(fieldFaultPrecedence, $._conversion_drop_group),
          name === "brace"
            ? seq(boundary, choice(close, suffix))
            : choice(close, seq(boundary, suffix)),
        ),
      );
    }),
  );
}

const elsePart = ($) => optional(seq($._line_start, $.else_clause));
const expressionColon = ($) => alias($._expression_colon, ":");

function literal($, prefix, parts) {
  return seq(
    prefix,
    $.string_open,
    repeat(parts),
    choice($.string_close, missing($, "string_close")),
  );
}

function text($, content = $.string_content) {
  return choice(
    content,
    $.escape_sequence,
    missing($, "escape"),
    $._source_issue,
  );
}

function interpolated($, prefix) {
  return literal(
    $,
    alias(prefix, $.string_prefix),
    choice(
      text($),
      $._named_escape,
      $.escaped_brace,
      $.replacement_field,
      issue($, "stray_brace"),
    ),
  );
}

function replacement($, spec) {
  return seq(
    alias($._field_open, "{"),
    choice(
      field("value", choice($._expressions, $.yield_expression)),
      missing($, "field_value"),
    ),
    optional("="),
    optional($.conversion),
    optional(spec),
    choice(
      alias($._field_close, "}"),
      prec.dynamic(fieldFaultPrecedence, missing($, "field_close")),
    ),
  );
}

function format($, fieldPart) {
  return seq(
    alias($._format_colon, ":"),
    repeat(choice(text($, $.format_text), $._named_escape, fieldPart)),
  );
}

function following(...options) {
  return optional(seq(",", optional(choice(...options))));
}

function signatureRules(typed) {
  const prefix = typed ? "_function" : "_lambda";
  const node = ($, name) => alias($[`${prefix}_${name}`], $[name]);
  const required = ($) => node($, "parameter");
  const defaulted = ($) => node($, "default_parameter");
  const name = ($) => field("name", $._name);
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
      const keyword = $[`${prefix}_keyword_parameters`];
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
        choice(required($), defaulted($)),
        following(
          $[`${prefix}_keyword_parameters`],
          seq(node($, "variadic_keyword_parameter"), optional(",")),
        ),
      ),
    ...Object.fromEntries(
      ["before", "after"].flatMap((position) =>
        [false, true].map((hasDefault) => {
          const state = (pos, def) =>
            `${prefix}_${pos}_${def ? "default" : "required"}`;
          return [
            state(position, hasDefault),
            ($) => {
              const remaining = [
                $[state(position, true)],
                $[`${prefix}_star_parameters`],
              ];
              if (!hasDefault) remaining.push($[state(position, false)]);
              if (position === "before") {
                const after = [
                  $[state("after", true)],
                  $[`${prefix}_star_parameters`],
                ];
                if (!hasDefault) after.push($[state("after", false)]);
                remaining.push(seq("/", following(...after)));
              }
              return seq(
                hasDefault ? defaulted($) : required($),
                following(...remaining),
              );
            },
          ];
        }),
      ),
    ),
    [typed ? "parameters" : "lambda_parameters"]: ($) =>
      choice(
        $[`${prefix}_before_required`],
        $[`${prefix}_before_default`],
        $[`${prefix}_star_parameters`],
      ),
  };
}

const hardKeywords =
  "False None True and as assert async await break class continue def del elif else except finally for from global if import in is lambda nonlocal not or pass raise return try while with yield".split(
    " ",
  );
const softNames = ($) => [
  ...["match", "case", "type", "lazy"].map((name) => alias(name, $.identifier)),
  alias($._continued_case_name, $.identifier),
];

export default grammar({
  name: "python",
  word: ($) => $.identifier,
  reserved: {
    global: (_) => hardKeywords,
    capture: (_) => [...hardKeywords, "_"],
    conversion: (_) => [],
  },
  extras: ($) => [$._space, $.comment, $.line_continuation],
  externals: ($) => [
    $._line_start,
    $._indent,
    $._match_indent,
    $._case_probe,
    $._case_branch,
    $._case_dedent,
    $._case_margin,
    $._allow_case_break,
    $._continued_case,
    $._case_colon,
    $._recovered_case_start,
    ...clauseSuites.map((name) => $[`_${name}_suite_start`]),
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
    ...issueTokens($),
    $._grouped_integer_start,
    $._based_integer_start,
    $._float_start,
    $._imaginary_start,
    $._partial_based_integer,
    $._partial_float_start,
    $._number_separator,
    $._fraction_digits,
    $._lower_exponent,
    $._upper_exponent,
    $._lower_imaginary_unit,
    $._upper_imaginary_unit,
    $._number_end,
    $._radix_prefix,
    $._radix_digits,
    $._radix_separator,
    $._radix_end,
    $._text_prefix,
    $._bytes_prefix,
    $._format_prefix,
    $._template_prefix,
    $.string_open,
    $.string_close,
    $.string_content,
    $.escape_sequence,
    $._named_escape_start,
    $._named_escape_open,
    $.unicode_name,
    $._named_escape_close,
    $._invalid_name_end,
    $._incomplete_name_end,
    $.escaped_brace,
    $._field_open,
    $._field_close,
    $._conversion_literal_start,
    $._conversion_probe,
    $._conversion_branch,
    $._conversion_drop_group,
    $._conversion_paren_boundary,
    $._conversion_bracket_boundary,
    $._conversion_brace_boundary,
    $._plain_conversion,
    $._allow_conversion_quote,
    $._format_colon,
    $._expression_colon,
    $._invalid_lazy,
    $._field_lambda_end,
    $.format_text,
    $.comment_marker,
    $.comment_content,
    $._comment_end,
    $._recovery,
  ],
  conflicts: ($) => [
    [$._stay_in_suite, $._leave_suite],
    [$._keep_conversion_quote, $._leave_conversion_quote],
    [$.if_statement],
    [$._primary, $._single_target, $._target],
    [$._atom, $._single_target, $._target],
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
    [$._name, $.match_statement],
    [$._mapping_arguments],
    [$._keyword_arguments],
    [$.list, $.list_target],
    [$.tuple, $.tuple_target],
  ],
  rules: {
    file: ($) => repeat($._line),
    _line: ($) =>
      seq(
        optional(seq($._stay_in_suite, $._case_branch)),
        choice(
          $._line_start,
          issue($, "unexpected_indent"),
          issue($, "bad_dedent"),
          issue($, "tab_indent"),
        ),
        $._statement,
      ),

    _simple_line: ($) => {
      const item = choice(
        seq(repeat($._source_issue), $._simple, repeat($._source_issue)),
        repeat1($._source_issue),
      );
      return seq(item, repeat(seq(";", item)), optional(";"), $._newline);
    },
    expression_statement: ($) => $._expressions,
    pass_statement: (_) => "pass",
    assignment: ($) =>
      seq(
        $._assigned_target,
        repeat(seq(repeat($._source_issue), $._assigned_target)),
        $._assignment_value,
      ),
    _assigned_target: ($) =>
      seq(choice(field("target", $._targets), issue($, "unassignable")), "="),
    _assignment_value: ($) =>
      assignmentValue($, choice($._expressions, $.yield_expression)),
    _unassignable: ($) =>
      choice(
        nonTargetAtom($),
        $.starred_expression,
        $._damaged_target_container,
        alias($._damaged_target_list, $.expression_list),
        $.call,
        $.conditional_expression,
        $.lambda_expression,
        $.await_expression,
        $.comparison,
        ...Object.keys(operationTypes).map((rule) => operation($, rule)),
        prec.dynamic(
          -1,
          choice(
            $.parenthesized_expression,
            $.expression_list,
            $.tuple,
            $.list,
          ),
        ),
      ),
    _damaged_target_container: ($) =>
      choice(
        alias($._damaged_group, $.parenthesized_expression),
        alias($._damaged_tuple, $.tuple),
        alias($._damaged_list, $.list),
      ),
    _damaged_group: ($) =>
      parens($, choice($.starred_expression, $._damaged_target_container)),
    _damaged_tuple: ($) =>
      parens(
        $,
        damagedSequence(
          $._star_named_expression,
          $._damaged_target_container,
          true,
        ),
      ),
    _damaged_list: ($) =>
      brackets(
        $,
        damagedSequence(
          $._star_named_expression,
          $._damaged_target_container,
          false,
        ),
      ),
    _damaged_target_list: ($) =>
      damagedSequence($._star_expression, $._damaged_target_container, true),
    if_statement: ($) =>
      seq(
        "if",
        required($, "condition", $._named_expression, "condition"),
        headerBody($, alias($._if_suite, $.suite)),
        repeat(seq($._line_start, $.elif_clause)),
        elsePart($),
      ),
    elif_clause: ($) =>
      seq(
        "elif",
        required($, "condition", $._named_expression, "condition"),
        headerBody($, alias($._if_suite, $.suite)),
      ),
    else_clause: ($) => seq("else", headerBody($)),
    suite: ($) => suite($, null),
    ...Object.fromEntries(
      clauseSuites.map((name) => [
        `_${name}_suite`,
        ($) => suite($, $[`_${name}_suite_start`]),
      ]),
    ),
    ...Object.fromEntries(
      Object.entries(delimiters).map(([name, [open]]) => [
        `_${name}_start`,
        ($) =>
          seq(alias($[`_open_${name}`], open), optional($._group_case_choice)),
      ]),
    ),
    _group_case_choice: ($) =>
      choice(
        seq($._stay_in_suite, $._case_branch),
        seq($._leave_suite, $._case_branch, $._allow_case_break),
      ),
    _stay_in_suite: ($) => $._case_probe,
    _leave_suite: ($) => $._case_probe,
    _suite_statements: ($) =>
      seq(
        $._statement,
        repeat($._line),
        choice(
          $._dedent,
          prec.dynamic(-1, seq($._leave_suite, $._case_branch, $._case_dedent)),
        ),
      ),
    parenthesized_expression: ($) =>
      parens($, choice($._named_expression, $.yield_expression)),
    _name: ($) =>
      choice($.identifier, alias("_", $.identifier), ...softNames($)),
    _continued_case_name: ($) =>
      prec.dynamic(1, seq($._continued_case, $._group_case_choice)),
    _capture_name: ($) =>
      choice(reserved("capture", $.identifier), ...softNames($)),
    _expression: ($) =>
      choice($._or, $.conditional_expression, $.lambda_expression),
    _named_expression: ($) => choice($.assignment_expression, $._expression),
    assignment_expression: ($) =>
      seq(field("target", $._name), ":=", assignmentValue($, $._expression)),
    conditional_expression: ($) =>
      seq(
        field("consequence", $._or),
        "if",
        field("condition", $._or),
        "else",
        field("alternative", $._expression),
      ),
    lambda_expression: ($) =>
      choice(
        seq($._lambda_header, expressionColon($), field("body", $._expression)),
        issue($, "field_lambda"),
      ),
    _lambda_header: ($) =>
      seq("lambda", optional(field("parameters", $.lambda_parameters))),
    _field_lambda: ($) => seq($._lambda_header, $._field_lambda_end),

    _or: ($) => choice($._and, operation($, "_or_pair")),
    _or_pair: ($) => binaryPair($, $._or, "or", $._and),
    _and: ($) => choice($._not, operation($, "_and_pair")),
    _and_pair: ($) => binaryPair($, $._and, "and", $._not),
    _not: ($) => choice(operation($, "_negation"), $.comparison, $._bit_or),
    _negation: ($) =>
      seq(field("operator", "not"), required($, "operand", $._not, "operand")),
    comparison: ($) =>
      seq(
        field("left", $._bit_or),
        repeat1(
          seq(
            field(
              "operator",
              choice(
                "==",
                "!=",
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
            required($, "right", $._bit_or, "operand"),
          ),
        ),
      ),
    ...binaryLevels(),
    _factor: ($) => choice(operation($, "_unary_factor"), $._power),
    _unary_factor: ($) =>
      seq(
        field("operator", choice("+", "-", "~")),
        required($, "operand", $._factor, "operand"),
      ),
    _power: ($) => choice(operation($, "_power_pair"), $._await_primary),
    _power_pair: ($) => binaryPair($, $._await_primary, "**", $._factor),
    _await_primary: ($) => choice($._primary, $.await_expression),
    await_expression: ($) =>
      seq("await", required($, "operand", $._primary, "operand")),
    _primary: ($) => choice($._atom, $.attribute, $.call, $.subscript),
    attribute: ($) =>
      seq(field("object", $._primary), ".", field("name", $._name)),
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
      seq(field("name", $._name), "=", field("value", $._expression)),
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
        $._name,
        $.parenthesized_expression,
        $.tuple,
        $.list,
        nonTargetAtom($),
      ),
    boolean: (_) => choice("True", "False"),
    none: (_) => "None",
    ellipsis: (_) => "...",
    integer: ($) =>
      choice(
        alias(/0+|[1-9][0-9]*/, $.decimal_digits),
        seq($._grouped_integer_start, $._digitpart, $._number_end),
        seq(
          $._based_integer_start,
          choice(
            basedInteger($, "b", /[01]+/, $.binary_digits),
            basedInteger($, "o", /[0-7]+/, $.octal_digits),
            basedInteger($, "x", /[0-9a-fA-F]+/, $.hex_digits),
          ),
          $._number_end,
        ),
        seq(
          alias(
            choice($._partial_based_integer, token(seq(digits, "_"))),
            $.number_fragment,
          ),
          missing($, "digits"),
        ),
        $._damaged_radix_integer,
      ),
    _damaged_radix_integer: ($) => {
      const bad = issue($, "bad_base_digits");
      const run = choice(alias($._radix_digits, $.number_fragment), bad);
      const separator = alias($._radix_separator, $.number_fragment);
      return seq(
        alias($._radix_prefix, $.number_fragment),
        bad,
        repeat(choice(run, seq(separator, run))),
        optional(seq(separator, missing($, "digits"))),
        $._radix_end,
      );
    },
    float: ($) =>
      choice(
        seq($._float_start, $._float_body, $._number_end),
        seq(
          $._partial_float_start,
          alias(
            token(
              choice(
                seq(mantissa, /[eE]/, optional(choice("+", "-"))),
                seq(choice(fraction, exponentFloat), "_"),
              ),
            ),
            $.number_fragment,
          ),
          missing($, "digits"),
        ),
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
      const fraction = digitGroups(
        $,
        /[0-9]+/,
        $.decimal_digits,
        $._fraction_digits,
      );
      return choice(
        seq($._digitpart, $.exponent_part),
        seq($._digitpart, ".", optional(fraction), optional($.exponent_part)),
        seq(".", fraction, optional($.exponent_part)),
      );
    },
    exponent_part: ($) =>
      seq(
        choice(alias($._lower_exponent, "e"), alias($._upper_exponent, "E")),
        optional(choice("+", "-")),
        $._digitpart,
      ),
    identifier: (_) => namePattern,
    _star_named_expression: ($) =>
      choice($.starred_expression, $._named_expression),
    _star_expression: ($) => choice($.starred_expression, $._expression),
    starred_expression: ($) => seq("*", $._bit_or),
    _unpacked_expression: ($) => seq("*", $._expression),
    _expressions: ($) => choice($._expression, $.expression_list),
    expression_list: ($) => tupleItems($._star_expression),
    tuple: ($) => parens($, optional(tupleItems($._star_named_expression))),
    list: ($) => brackets($, optional(commaList($._star_named_expression))),
    set: ($) => braces($, commaList($._star_named_expression)),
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
      brackets($, seq(field("body", $._star_named_expression), $._clauses)),
    set_comprehension: ($) =>
      braces($, seq(field("body", $._star_named_expression), $._clauses)),
    dictionary_comprehension: ($) =>
      braces(
        $,
        seq(
          field(
            "body",
            choice(
              $.dictionary_pair,
              alias($._comprehension_unpacking, $.dictionary_unpacking),
            ),
          ),
          $._clauses,
        ),
      ),
    generator_expression: ($) =>
      parens(
        $,
        seq(
          field(
            "body",
            choice(
              $._named_expression,
              alias($._unpacked_expression, $.starred_expression),
            ),
          ),
          $._clauses,
        ),
      ),
    _comprehension_unpacking: ($) => seq("**", $._expression),
    _clauses: ($) => repeat1(seq($.for_clause, repeat($.if_clause))),
    for_clause: ($) =>
      seq(
        optional("async"),
        "for",
        field("target", $._targets),
        "in",
        field("iterable", $._or),
      ),
    if_clause: ($) => seq("if", field("condition", $._or)),

    _single_target: ($) =>
      choice(
        $._name,
        $.attribute,
        $.subscript,
        alias($._grouped_single_target, $.parenthesized_target),
      ),
    _grouped_single_target: ($) => parens($, $._single_target),
    parenthesized_target: ($) => parens($, $._target),
    _target: ($) =>
      choice(
        $._name,
        $.attribute,
        $.subscript,
        $.parenthesized_target,
        $.list_target,
        $.tuple_target,
      ),
    starred_target: ($) => seq("*", $._target),
    _extra_target: ($) => $.starred_target,
    _target_sequence: ($) =>
      unpackingSequence($._target, $.starred_target, issue($, "extra_target")),
    list_target: ($) =>
      brackets(
        $,
        optional(choice($._target, $.starred_target, $._target_sequence)),
      ),
    tuple_target: ($) => parens($, optional($._target_sequence)),
    _targets: ($) => choice($._target, $.target_list),
    target_list: ($) => $._target_sequence,
    yield_expression: ($) =>
      seq(
        "yield",
        optional(choice(seq("from", $._expression), $._expressions)),
      ),
    _statement: ($) =>
      choice($._simple_line, seq(repeat($._source_issue), $._compound)),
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
      choice($._name, $.attribute, $.subscript, $.deletion_group),
    deletion_group: ($) =>
      choice(
        parens($, optional(commaList($._delete_target))),
        brackets($, optional(commaList($._delete_target))),
      ),
    global_statement: ($) => seq("global", separated($._name)),
    nonlocal_statement: ($) => seq("nonlocal", separated($._name)),
    dotted_name: ($) => seq($._name, repeat(seq(".", $._name))),
    import_item: ($) =>
      seq(
        field("name", $.dotted_name),
        optional(seq("as", field("alias", $._name))),
      ),
    from_import_item: ($) =>
      seq(field("name", $._name), optional(seq("as", field("alias", $._name)))),
    import_statement: ($) =>
      seq(optional("lazy"), "import", separated($.import_item)),
    from_import_statement: ($) =>
      seq(
        optional(choice("lazy", issue($, "lazy_modifier"))),
        "from",
        field("module", choice($.dotted_name, $.relative_module)),
        "import",
        choice(
          "*",
          separated($.from_import_item),
          parens($, commaList($.from_import_item)),
        ),
      ),
    _lazy_modifier: ($) => alias($._invalid_lazy, "lazy"),
    relative_module: ($) =>
      seq(repeat1(choice(".", "...")), optional($.dotted_name)),
    type_alias_statement: ($) =>
      seq(
        "type",
        field("name", $._name),
        optional($.type_parameters),
        "=",
        field("value", $._expression),
      ),
    type_parameters: ($) => brackets($, commaList($.type_parameter)),
    type_parameter: ($) =>
      choice(
        seq(
          field("name", $._name),
          optional(seq(":", field("bound", $._expression))),
          optional(seq("=", field("default", $._expression))),
        ),
        seq(
          "*",
          field("name", $._name),
          optional(seq("=", field("default", $._star_expression))),
        ),
        seq(
          "**",
          field("name", $._name),
          optional(seq("=", field("default", $._expression))),
        ),
      ),
    while_statement: ($) =>
      seq(
        "while",
        required($, "condition", $._named_expression, "condition"),
        headerBody($, alias($._loop_suite, $.suite)),
        elsePart($),
      ),
    for_statement: ($) =>
      seq(
        optional("async"),
        "for",
        field("target", $._targets),
        "in",
        field("iterable", $._expressions),
        headerBody($, alias($._loop_suite, $.suite)),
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
        headerBody($, alias($._try_suite, $.suite)),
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
    finally_clause: ($) => seq("finally", headerBody($)),
    _try_else_clause: ($) =>
      seq("else", headerBody($, alias($._try_else_suite, $.suite))),
    default_except_clause: ($) =>
      seq("except", headerBody($, alias($._default_except_suite, $.suite))),
    except_clause: ($) =>
      seq(
        "except",
        $._exception_spec,
        headerBody($, alias($._except_suite, $.suite)),
      ),
    except_group_clause: ($) =>
      seq(
        "except",
        "*",
        $._exception_spec,
        headerBody($, alias($._except_group_suite, $.suite)),
      ),
    _exception_spec: ($) =>
      choice(
        commaList(field("type", $._expression)),
        seq(field("type", $._expression), "as", field("name", $._name)),
      ),
    function_definition: ($) =>
      seq(
        optional("async"),
        "def",
        field("name", $._name),
        optional($.type_parameters),
        parens($, optional(field("parameters", $.parameters))),
        optional(seq("->", field("return_type", $._expression))),
        headerBody($),
      ),
    class_definition: ($) =>
      seq(
        "class",
        field("name", $._name),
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
    match_statement: ($) =>
      seq(
        "match",
        field("subject", choice($._named_expression, $.subject_list)),
        choice(":", prec.dynamic(-1, missing($, "colon"))),
        bodyOrMissing(
          $,
          seq(
            $._newline,
            choice($._match_indent, issue($, "tab_indent")),
            $.case_clause,
            repeat(
              choice(
                seq(
                  choice($._line_start, issue($, "tab_indent")),
                  $.case_clause,
                ),
                seq(
                  choice(
                    seq($._case_margin, issue($, "case_excess")),
                    prec.dynamic(2, $._recovered_case_start),
                  ),
                  alias($._case_with_colon, $.case_clause),
                ),
              ),
            ),
            $._dedent,
          ),
        ),
      ),
    subject_list: ($) => tupleItems($._star_named_expression),
    _case_suite: ($) =>
      suite($, null, optional(seq($._stay_in_suite, $._case_branch))),
    case_clause: ($) =>
      seq(
        $._case_header,
        choice(alias($._case_colon, ":"), missing($, "colon")),
        $._case_body,
      ),
    _case_with_colon: ($) =>
      seq($._case_header, alias($._case_colon, ":"), $._case_body),
    _case_body: ($) =>
      bodyOrMissing(
        $,
        choice(
          field("body", alias($._case_suite, $.suite)),
          prec.dynamic(
            -1,
            seq(
              $._newline,
              $._leave_suite,
              $._case_branch,
              issue($, "case_empty_body"),
            ),
          ),
        ),
      ),
    _case_header: ($) =>
      seq(
        "case",
        field("pattern", choice($._pattern, $.open_sequence_pattern)),
        optional(seq("if", field("guard", $._named_expression))),
      ),
    _pattern: ($) => choice($.as_pattern, $.or_pattern, $._closed_pattern),
    as_pattern: ($) =>
      seq(
        field("pattern", choice($.or_pattern, $._closed_pattern)),
        "as",
        field("target", $.capture_pattern),
      ),
    or_pattern: ($) =>
      seq($._closed_pattern, repeat1(seq("|", $._closed_pattern))),
    _closed_pattern: ($) =>
      choice(
        $.capture_pattern,
        $.wildcard_pattern,
        $.literal_pattern,
        $.value_pattern,
        $.class_pattern,
        $.group_pattern,
        $.sequence_pattern,
        $.mapping_pattern,
      ),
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
      choice(
        seq($.string_literal, repeat1($.string_literal)),
        seq($.bytes_literal, repeat1($.bytes_literal)),
      ),
    value_pattern: ($) => seq($._name, repeat1(seq(".", $._name))),
    group_pattern: ($) => parens($, $._pattern),
    star_pattern: ($) =>
      seq("*", choice($.capture_pattern, $.wildcard_pattern)),
    _extra_pattern: ($) => $.star_pattern,
    _pattern_sequence: ($) =>
      unpackingSequence($._pattern, $.star_pattern, issue($, "extra_pattern")),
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
        field("key", choice($.literal_pattern, $.value_pattern)),
        ":",
        field("pattern", $._pattern),
      ),
    rest_pattern: ($) => seq("**", $.capture_pattern),
    class_pattern: ($) =>
      seq(
        field("class", choice($._name, $.value_pattern)),
        parens(
          $,
          optional(
            seq(
              choice(
                seq(
                  separated($._pattern),
                  optional(seq(",", separated($.keyword_pattern))),
                ),
                separated($.keyword_pattern),
              ),
              optional(","),
            ),
          ),
        ),
      ),
    keyword_pattern: ($) =>
      seq(field("name", $._name), "=", field("pattern", $._pattern)),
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
        seq(
          choice($.string_literal, $.formatted_string),
          repeat1(choice($.string_literal, $.formatted_string)),
        ),
        seq($.bytes_literal, repeat1($.bytes_literal)),
        seq($.template_string, repeat1($.template_string)),
      ),
    string_literal: ($) =>
      literal(
        $,
        optional(alias($._text_prefix, $.string_prefix)),
        choice(text($), $._named_escape),
      ),
    bytes_literal: ($) =>
      literal(
        $,
        alias($._bytes_prefix, $.string_prefix),
        choice(text($), issue($, "non_ascii")),
      ),
    formatted_string: ($) => interpolated($, $._format_prefix),
    template_string: ($) => interpolated($, $._template_prefix),
    _named_escape: ($) =>
      choice(
        $.named_unicode_escape,
        missing($, "named_escape"),
        seq(
          alias($._named_escape_fragment, $.named_unicode_escape),
          $._source_issue,
        ),
      ),
    _braced_escape_start: ($) =>
      seq(
        alias($._named_escape_start, "\\N"),
        alias($._named_escape_open, "{"),
      ),
    named_unicode_escape: ($) =>
      seq(
        $._braced_escape_start,
        field("name", $.unicode_name),
        alias($._named_escape_close, "}"),
      ),
    _empty_named_escape: ($) =>
      seq($._braced_escape_start, alias($._named_escape_close, "}")),
    _named_escape_fragment: ($) =>
      choice(
        alias($._named_escape_start, "\\N"),
        seq($._braced_escape_start, optional(field("name", $.unicode_name))),
      ),
    _invalid_named_escape: ($) =>
      choice(
        alias($._empty_named_escape, $.named_unicode_escape),
        seq(
          alias($._named_escape_fragment, $.named_unicode_escape),
          $._invalid_name_end,
        ),
      ),
    _incomplete_named_escape: ($) =>
      seq(
        alias($._named_escape_fragment, $.named_unicode_escape),
        $._incomplete_name_end,
      ),
    replacement_field: ($) => replacement($, $.format_spec),
    _nested_field: ($) =>
      replacement($, alias($._nested_format, $.format_spec)),
    conversion: ($) => {
      const invalid = field(
        "issue",
        alias($._conversion_outcome, $.syntax_issue),
      );
      return seq(
        "!",
        $._conversion_quote_choice,
        requiredAfterSourceIssues(
          $,
          prec.dynamic(fieldFaultPrecedence, missing($, "conversion_name")),
          choice(
            seq(
              prec.dynamic(
                1,
                field("name", alias(choice("s", "r", "a"), $.conversion_name)),
              ),
              repeat($._source_issue),
              optional(invalid),
            ),
            invalid,
          ),
        ),
      );
    },
    _quoted_conversion: ($) =>
      seq(
        $._conversion_literal_start,
        choice(
          $.string_literal,
          $.bytes_literal,
          $.formatted_string,
          $.template_string,
        ),
        $._conversion_quote_choice,
      ),
    _conversion_quote_choice: ($) =>
      choice(
        $._plain_conversion,
        prec.dynamic(1, seq($._leave_conversion_quote, $._conversion_branch)),
        seq(
          $._keep_conversion_quote,
          $._conversion_branch,
          $._allow_conversion_quote,
        ),
      ),
    _conversion_outcome: ($) =>
      prec.dynamic(
        fieldFaultPrecedence,
        alias($._conversion_reason, $.invalid_syntax),
      ),
    _conversion_number: ($) => choice($.integer, $.float, $.imaginary),
    _conversion_reason: ($) =>
      alias(
        choice(conversionPart($), $._conversion_sequence),
        $.invalid_conversion,
      ),
    _conversion_sequence: ($) => {
      const part = conversionPart($);
      return seq(part, repeat1(choice(part, $._source_issue)));
    },
    _keep_conversion_quote: ($) => $._conversion_probe,
    _leave_conversion_quote: ($) => $._conversion_probe,
    _conversion_group: ($) => conversionGroup($, false),
    _balanced_conversion_group: ($) => conversionGroup($, true),
    format_spec: ($) => format($, alias($._nested_field, $.replacement_field)),
    _nested_format: ($) =>
      format($, field("issue", alias($._nesting_outcome, $.syntax_issue))),
    _nesting_outcome: ($) => alias($._nesting_reason, $.invalid_syntax),
    _nesting_reason: ($) => alias($._excess_field, $.excess_format_nesting),
    _excess_field: ($) => alias($._nested_field, $.replacement_field),
    ...signatureRules(true),
    ...signatureRules(false),
    _source_issue: ($) => choice(issue($, "nul"), issue($, "encoding")),
    comment: ($) =>
      seq(
        $.comment_marker,
        repeat(choice($.comment_content, $._source_issue)),
        $._comment_end,
      ),
    ...issueRules,
  },
});
