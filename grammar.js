const hardKeywords =
  "False None True and as assert async await break class continue def del elif else except finally for from global if import in is lambda nonlocal not or pass raise return try while with yield".split(
    " ",
  );
const softKeywords = ["case", "match", "type"];
const keywords = [...hardKeywords, ...softKeywords];
const keywordToken = ($, word) => $[`_keyword_${word}`];
const keyword = ($, word, name = word) => alias(keywordToken($, word), name);
const softNames = ($) =>
  softKeywords.map((word) => keyword($, word, $.identifier));
function leading(item, last) {
  return seq(repeat(seq(item, ",")), last);
}

function separated(item) {
  return leading(item, item);
}

function commaList(item) {
  return choice(item, tupleItems(item));
}

function twoOrMore(item) {
  return seq(item, repeat1(item));
}

function tupleItems(item) {
  return seq(repeat1(seq(item, ",")), optional(item));
}

function following(...options) {
  return optional(seq(",", optional(choice(...options))));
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

function importItem($, name) {
  return seq(
    field("name", name),
    optional(seq(keyword($, "as"), field("alias", $._binding_name))),
  );
}

function importItems($, item) {
  return choice(separated(item), parens($, commaList(item)));
}

const binaryOperators = [
  ["|"],
  ["^"],
  ["&"],
  ["<<", ">>"],
  ["+", "-"],
  ["*", "@", "/", "//", "%"],
];
const arithmeticOperators = [...binaryOperators.flat(), "**"];

function binary(operand, operator) {
  return seq(
    field("left", operand),
    field("operator", operator),
    field("right", operand),
  );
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

const condition = ($) => field("condition", $._named_expression);
const body = ($) => field("body", $.suite);
const elsePart = ($) => optional(seq($._clause_start, $.else_clause));

function blockStart($, name, ...header) {
  return choice(
    seq(...header, $._block_newline, $._indent, $._first_line_start),
    seq($[name], optional($._block_newline), $._line_start),
  );
}

function line($, item) {
  return optional(choice(item, $._block_newline));
}

function block($, start, item, first) {
  return seq(
    choice(
      seq(start, item),
      seq(first, repeat(seq(line($, item), $._next_line)), optional(item)),
    ),
    $._dedent,
  );
}

function header($, word, ...parts) {
  return seq(keyword($, word), ...parts, ":");
}

const expressionColon = ($) => alias($._expression_colon, ":");

function literal($, prefix, parts) {
  return seq(prefix, $.string_open, repeat(parts), $.string_close);
}

function interpolatedParts($, text) {
  return choice(
    text,
    $.escape_sequence,
    $.named_unicode_escape,
    $.escaped_brace,
    $.replacement_field,
  );
}

function interpolated($, prefix) {
  return literal(
    $,
    alias(prefix, $.string_prefix),
    interpolatedParts($, $.string_content),
  );
}

function numericEscape($, start, marker, digits) {
  return seq(
    alias(start, marker),
    field("digits", alias(digits, $.escape_digits)),
  );
}

function comprehension($, wrap, body) {
  return wrap($, seq(field("body", body), $._clauses));
}

function grouped($, name, node, ...contents) {
  return prec(1, parens($, choice(...contents, alias($[name], node))));
}

const references = ($) => [
  alias($._plain_attribute, $.attribute),
  alias($._plain_subscript, $.subscript),
  alias($._grouped_attribute, $.attribute),
  alias($._grouped_subscript, $.subscript),
];
const singleTargets = ($) => [
  $._binding_name,
  ...references($),
  alias($._grouped_target, $.parenthesized_target),
];

const inversions = ($) => [
  alias($._negation, $.unary_expression),
  $.comparison,
  $._bitwise_or,
];
const unpacked = ($) => alias($._unpacked_expression, $.starred_expression);
const primaries = ($) => [$._plain_primary, $._grouped_primary];

function primaryRules(root, base) {
  const primary = ($) => $[`_${root}_primary`];
  return {
    [`_${root}_primary`]: ($) =>
      choice(
        ...base($),
        alias($[`_${root}_attribute`], $.attribute),
        alias($[`_${root}_call`], $.call),
        alias($[`_${root}_subscript`], $.subscript),
      ),
    [`_${root}_attribute`]: ($) =>
      seq(field("object", primary($)), ".", field("name", $._binding_name)),
    [`_${root}_call`]: ($) =>
      seq(
        field("function", primary($)),
        field("arguments", choice($.argument_list, $.generator_expression)),
      ),
    [`_${root}_subscript`]: ($) => seq(field("object", primary($)), $._indices),
  };
}

function signatureRules(typed) {
  const owner = typed ? "function" : "lambda";
  const rule = ($, name) => $[`_${owner}_${name}`];
  const node = ($, name) => alias($[`${owner}_${name}`], $[name]);
  const plain = ($) => node($, "parameter");
  const defaulted = ($) => node($, "default_parameter");
  const mapping = ($) =>
    seq(node($, "variadic_keyword_parameter"), optional(","));
  const name = ($) => field("name", $._binding_name);
  const parameter = ($, annotation = $._expression) =>
    typed
      ? seq(name($), optional(seq(":", field("annotation", annotation))))
      : name($);
  const starParameters = ($) =>
    choice(
      mapping($),
      seq("*", ",", rule($, "keyword_parameters")),
      seq(
        node($, "variadic_parameter"),
        following(rule($, "keyword_parameters"), mapping($)),
      ),
    );
  const afterOptional = ($) =>
    seq(
      optional(rule($, "optional")),
      choice(seq(defaulted($), optional(",")), starParameters($)),
    );
  const afterRequired = ($) =>
    seq(
      optional(rule($, "required")),
      choice(seq(plain($), optional(",")), afterOptional($)),
    );
  return {
    [`${owner}_parameter`]: ($) => parameter($),
    [`${owner}_default_parameter`]: ($) =>
      seq(parameter($), "=", field("default", $._expression)),
    [`${owner}_variadic_parameter`]: ($) =>
      seq("*", parameter($, $._star_expression)),
    [`${owner}_variadic_keyword_parameter`]: ($) => seq("**", parameter($)),
    [`_${owner}_keyword_parameters`]: ($) => {
      const item = choice(plain($), defaulted($));
      return leading(item, seq(item, following(mapping($))));
    },
    [`_${owner}_required`]: ($) => repeat1(seq(plain($), ",")),
    [`_${owner}_optional`]: ($) => repeat1(seq(defaulted($), ",")),
    [typed ? "parameters" : "lambda_parameters"]: ($) =>
      choice(
        afterRequired($),
        seq(rule($, "required"), "/", following(afterRequired($))),
        seq(
          optional(rule($, "required")),
          rule($, "optional"),
          "/",
          following(afterOptional($)),
        ),
      ),
  };
}

export default grammar({
  name: "python",
  extras: ($) => [/[ \t\f\r\n]/, $._space, $.comment, $.line_continuation],
  externals: ($) => [
    $.identifier,
    $._underscore,
    ...keywords.map((word) => keywordToken($, word)),
    $._line_start,
    $._outer_line_start,
    $._clause_start,
    $._indent,
    $._first_line_start,
    $._inline_suite_start,
    $._dedent,
    $._newline,
    $._block_newline,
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
    $._hex_escape_digits,
    $._short_escape_digits,
    $._long_escape_digits,
    $._named_escape_start,
    $._named_escape_open,
    $.unicode_name,
    $._named_escape_close,
    $.escaped_brace,
    $._field_open,
    $._field_close,
    $._debug_equal,
    $._conversion_start,
    $.conversion_name,
    $._format_colon,
    $._expression_colon,
    $._arrow,
    $._not_equal_end,
    $._barry_not_equal_end,
    $._lazy_import,
    $._ordinary_module_start,
    $._future_module_start,
    $._future_feature_start,
    $.format_text,
    $._comment_start,
    $.comment_content,
    $._comment_end,
    $._recovery,
  ],
  conflicts: ($) => [
    [$._grouped_reference, $._grouped_target],
    [$._grouped_reference, $._grouped_deletion],
    [$._grouped_reference, $._reference_item],
    [$._grouped_reference, $._grouped_primary, $._reference_item],
    [$._docstring_parts, $.concatenated_string],
    [$._future_preamble],
    [$._docstring, $._plain_primary],
    [$._plain_primary, $._target],
    [$._grouped_primary, $._target],
    [$.list, $.deletion_group],
    [$.tuple, $.deletion_group],
    [$._star_named_expression, $.with_item],
    [$.parenthesized_expression, $.with_item],
    [$._plain_primary, $._delete_target],
    [$._grouped_primary, $._delete_target],
    [$._binding_name, $._match_header],
    [$.list, $.list_target],
    [$.tuple, $.tuple_target],
  ],
  inline: ($) => [
    $._line_end,
    $._next_line,
    $._block,
    $._statement,
    $._simple,
    $._simple_line,
    $._compound,
    $._expression,
    $._named_expression,
    $._expressions,
    $._star_expression,
    $._targets,
  ],
  rules: {
    file: ($) =>
      seq(
        optional(seq($._line_start, $._future_preamble)),
        repeat(seq($._next_line, line($, $._statement))),
      ),
    _future_preamble: ($) => {
      const between = choice(
        ";",
        seq(optional(";"), $._line_end, $._next_line),
      );
      const statement = alias($._future_statement, $.from_import_statement);
      return seq(
        optional(seq(alias($._docstring, $.expression_statement), between)),
        statement,
        repeat(seq(between, statement)),
        repeat(seq(";", $._simple)),
        optional(";"),
        $._line_end,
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
    _simple: ($) =>
      choice(
        $.assignment,
        $.annotated_assignment,
        $.augmented_assignment,
        $.expression_statement,
        keyword($, "pass", $.pass_statement),
        keyword($, "break", $.break_statement),
        keyword($, "continue", $.continue_statement),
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
    _simple_line: ($) =>
      seq($._simple, repeat(seq(";", $._simple)), optional(";"), $._line_end),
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
    _statement: ($) => choice($._simple_line, $._compound),
    _line_end: ($) => choice($._newline, $._block_newline),
    _next_line: ($) =>
      choice($._line_start, $._outer_line_start, $._clause_start),
    _first_line: ($) => seq($._block_start, $._statement, $._next_line),
    _block: ($) => block($, $._block_start, $._statement, $._first_line),
    expression_statement: ($) => $._expressions,
    assignment: ($) =>
      seq(repeat1(seq(field("target", $._targets), "=")), $._assignment_value),
    _assignment_value: ($) =>
      field("value", choice($._expressions, $.yield_expression)),
    if_statement: ($) =>
      prec.right(
        seq(
          $._if_header,
          body($),
          repeat(seq($._clause_start, $.elif_clause)),
          elsePart($),
        ),
      ),
    _if_header: ($) => header($, "if", condition($)),
    elif_clause: ($) => seq($._elif_header, body($)),
    _elif_header: ($) => header($, "elif", condition($)),
    else_clause: ($) => seq($._else_header, body($)),
    _else_header: ($) => header($, "else"),
    suite: ($) => choice($._simple_line, $._block),
    _block_start: ($) => blockStart($, "_block_start"),
    _try_suite: ($) =>
      choice(seq($._inline_suite_start, $._simple_line), $._block),
    parenthesized_expression: ($) =>
      parens($, choice($._named_expression, $.yield_expression)),
    _binding_name: ($) =>
      choice($.identifier, alias($._underscore, $.identifier), ...softNames($)),
    _capture_name: ($) => choice($.identifier, ...softNames($)),
    _expression: ($) =>
      choice($._disjunction, $.conditional_expression, $.lambda_expression),
    _named_expression: ($) => choice($.assignment_expression, $._expression),
    assignment_expression: ($) =>
      seq(
        field("target", $._binding_name),
        ":=",
        field("value", $._expression),
      ),
    conditional_expression: ($) =>
      seq($._conditional_start, field("alternative", $._expression)),
    _conditional_start: ($) =>
      seq(
        field("consequence", $._disjunction),
        keyword($, "if"),
        field("condition", $._disjunction),
        keyword($, "else"),
      ),
    lambda_expression: ($) =>
      seq($._lambda_header, field("body", $._expression)),
    _lambda_header: ($) =>
      seq(
        keyword($, "lambda"),
        optional(field("parameters", $.lambda_parameters)),
        expressionColon($),
      ),

    _disjunction: ($) => choice($.boolean_expression, ...inversions($)),
    boolean_expression: ($) => {
      const pair = (word) => binary($._disjunction, keyword($, word));
      return choice(prec.left(1, pair("or")), prec.left(2, pair("and")));
    },
    _negation: ($) =>
      seq(
        field("operator", keyword($, "not")),
        field("operand", choice(...inversions($))),
      ),
    comparison: ($) =>
      seq(
        field("left", $._bitwise_or),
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
                keyword($, "in"),
                keyword($, "is"),
                seq(keyword($, "is"), keyword($, "not")),
                seq(keyword($, "not"), keyword($, "in")),
              ),
            ),
            field("right", $._bitwise_or),
          ),
        ),
      ),
    _bitwise_or: ($) =>
      choice(
        $.binary_expression,
        alias($._unary_factor, $.unary_expression),
        $.await_expression,
        ...primaries($),
      ),
    binary_expression: ($) => {
      const pair = (operator) => binary($._bitwise_or, operator);
      return choice(
        ...binaryOperators.flatMap((operators, level) =>
          operators.map((operator) => prec.left(level, pair(operator))),
        ),
        prec.right(binaryOperators.length + 1, pair("**")),
      );
    },
    _unary_factor: ($) =>
      prec(
        binaryOperators.length,
        seq(
          field("operator", choice("+", "-", "~")),
          field("operand", $._bitwise_or),
        ),
      ),
    await_expression: ($) =>
      seq(keyword($, "await"), field("operand", choice(...primaries($)))),
    ...primaryRules("plain", ($) => [
      $._binding_name,
      $.parenthesized_expression,
      $.tuple,
      $.list,
      $.integer,
      $.float,
      $.imaginary,
      $.string_literal,
      $.formatted_string,
      $.template_string,
      $.bytes_literal,
      $.concatenated_string,
      $.boolean,
      keyword($, "None", $.none),
      $.ellipsis,
      $.set,
      $.dictionary,
      $.generator_expression,
      $.list_comprehension,
      $.set_comprehension,
      $.dictionary_comprehension,
    ]),
    ...primaryRules("grouped", ($) => [
      alias($._grouped_reference, $.parenthesized_expression),
    ]),
    _reference: ($) => prec(1, choice($._binding_name, ...references($))),
    _grouped_reference: ($) =>
      grouped(
        $,
        "_grouped_reference",
        $.parenthesized_expression,
        $._reference,
      ),
    argument_list: ($) => parens($, optional($._arguments)),
    _arguments: ($) => {
      const positional = choice($._named_expression, $.starred_argument);
      return choice(
        commaList(positional),
        leading(positional, $._keyword_arguments),
      );
    },
    _keyword_arguments: ($) => {
      const item = choice($.keyword_argument, $.starred_argument);
      return choice(
        $.keyword_argument,
        seq(
          $.keyword_argument,
          ",",
          optional(
            choice(commaList(item), leading(item, $._mapping_arguments)),
          ),
        ),
        $._mapping_arguments,
      );
    },
    _mapping_arguments: ($) =>
      seq(
        $.mapping_argument,
        following(commaList(choice($.keyword_argument, $.mapping_argument))),
      ),
    keyword_argument: ($) =>
      seq($._argument_name, field("value", $._expression)),
    _argument_name: ($) => seq(field("name", $._binding_name), "="),
    starred_argument: ($) => seq("*", $._expression),
    mapping_argument: ($) => seq("**", $._expression),
    _indices: ($) =>
      brackets($, commaList(choice($.slice, $._named_expression, unpacked($)))),
    slice: ($) =>
      seq(
        optional(field("start", $._expression)),
        expressionColon($),
        optional(field("stop", $._expression)),
        optional(
          seq(expressionColon($), optional(field("step", $._expression))),
        ),
      ),

    boolean: ($) => choice(keyword($, "True"), keyword($, "False")),
    ellipsis: (_) => alias("...", "..."),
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
    _star_named_expression: ($) =>
      choice($.starred_expression, $._named_expression),
    _star_expression: ($) => choice($.starred_expression, $._expression),
    starred_expression: ($) => seq("*", $._bitwise_or),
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
      seq($._dictionary_key, field("value", $._expression)),
    _dictionary_key: ($) =>
      seq(field("key", $._expression), expressionColon($)),
    dictionary_unpacking: ($) => seq("**", $._bitwise_or),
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
      comprehension($, parens, choice($._named_expression, unpacked($))),
    _comprehension_unpacking: ($) => seq("**", $._expression),
    _clauses: ($) => repeat1(seq($.for_clause, repeat($.if_clause))),
    for_clause: ($) => seq($._for_start, field("iterable", $._disjunction)),
    _for_start: ($) =>
      seq(
        optional(keyword($, "async")),
        keyword($, "for"),
        field("target", $._targets),
        keyword($, "in"),
      ),
    if_clause: ($) => seq(keyword($, "if"), field("condition", $._disjunction)),

    _single_target: ($) => choice(...singleTargets($)),
    _grouped_target: ($) =>
      grouped($, "_grouped_target", $.parenthesized_target, $._reference),
    _target: ($) =>
      choice(
        ...singleTargets($),
        $.parenthesized_target,
        $.list_target,
        $.tuple_target,
      ),
    parenthesized_target: ($) =>
      parens($, choice($.parenthesized_target, $.list_target, $.tuple_target)),
    starred_target: ($) => seq("*", $._target),
    _target_sequence: ($) => tupleItems(choice($._target, $.starred_target)),
    list_target: ($) =>
      brackets($, optional(commaList(choice($._target, $.starred_target)))),
    tuple_target: ($) => parens($, optional($._target_sequence)),
    _targets: ($) => choice($._target, $.target_list),
    target_list: ($) => tupleItems(choice($._target, $.starred_target)),
    yield_expression: ($) =>
      seq(
        keyword($, "yield"),
        optional(
          choice(seq(keyword($, "from"), $._expression), $._expressions),
        ),
      ),
    annotated_assignment: ($) =>
      seq(
        field("target", $._annotation_target),
        ":",
        field("annotation", $._expression),
        optional(seq("=", $._assignment_value)),
      ),
    _annotation_target: ($) =>
      choice(
        $._binding_name,
        alias($._plain_attribute, $.attribute),
        alias($._plain_subscript, $.subscript),
        alias($._grouped_target, $.parenthesized_target),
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
    return_statement: ($) =>
      seq(keyword($, "return"), optional(field("value", $._expressions))),
    yield_statement: ($) => $.yield_expression,
    raise_statement: ($) =>
      seq(
        keyword($, "raise"),
        optional(
          seq(
            field("exception", $._expression),
            optional(seq(keyword($, "from"), field("cause", $._expression))),
          ),
        ),
      ),
    assert_statement: ($) =>
      seq(
        keyword($, "assert"),
        field("condition", $._expression),
        optional(seq(",", field("message", $._expression))),
      ),
    delete_statement: ($) =>
      seq(keyword($, "del"), commaList($._delete_target)),
    _delete_target: ($) =>
      choice(
        $._binding_name,
        ...references($),
        $.deletion_group,
        alias($._grouped_deletion, $.deletion_group),
      ),
    deletion_group: ($) =>
      choice(
        parens($, optional(tupleItems($._delete_target))),
        brackets($, optional(commaList($._delete_target))),
      ),
    _grouped_deletion: ($) =>
      grouped(
        $,
        "_grouped_deletion",
        $.deletion_group,
        $._reference,
        $.deletion_group,
      ),
    global_statement: ($) =>
      seq(keyword($, "global"), separated($._binding_name)),
    nonlocal_statement: ($) =>
      seq(keyword($, "nonlocal"), separated($._binding_name)),
    dotted_name: ($) => seq($._binding_name, repeat(seq(".", $._binding_name))),
    import_item: ($) => importItem($, $.dotted_name),
    from_import_item: ($) => importItem($, $._binding_name),
    import_statement: ($) =>
      seq(
        optional($._import_modifier),
        keyword($, "import"),
        separated($.import_item),
      ),
    from_import_statement: ($) => {
      const clause = seq(
        field("module", choice($.dotted_name, $.relative_module)),
        keyword($, "import"),
      );
      const items = importItems($, $.from_import_item);
      return choice(
        seq(
          keyword($, "from"),
          $._ordinary_module_start,
          clause,
          choice("*", items),
        ),
        seq($._import_modifier, keyword($, "from"), clause, items),
      );
    },
    _future_statement: ($) => {
      const item = seq($._future_feature_start, $.from_import_item);
      return seq(
        keyword($, "from"),
        $._future_module_start,
        field("module", $.dotted_name),
        keyword($, "import"),
        importItems($, item),
      );
    },
    _import_modifier: ($) => alias($._lazy_import, "lazy"),
    relative_module: ($) => seq(repeat1("."), optional($.dotted_name)),
    type_alias_statement: ($) =>
      seq(
        keyword($, "type"),
        field("name", $._binding_name),
        optional($.type_parameters),
        "=",
        field("value", $._expression),
      ),
    type_parameters: ($) => brackets($, commaList($.type_parameter)),
    type_parameter: ($) => {
      const name = field("name", $._binding_name);
      const value = (expression) =>
        optional(seq("=", field("default", expression)));
      return choice(
        seq(
          name,
          optional(seq(":", field("bound", $._expression))),
          value($._expression),
        ),
        seq("*", name, value($._star_expression)),
        seq("**", name, value($._expression)),
      );
    },
    while_statement: ($) =>
      prec.right(seq($._while_header, body($), elsePart($))),
    _while_header: ($) => header($, "while", condition($)),
    for_statement: ($) => prec.right(seq($._for_header, body($), elsePart($))),
    _for_header: ($) =>
      seq($._for_start, field("iterable", $._expressions), ":"),
    with_statement: ($) => seq($._with_header, body($)),
    _with_header: ($) =>
      seq(
        optional(keyword($, "async")),
        header(
          $,
          "with",
          choice(
            prec.dynamic(
              1,
              parens(
                $,
                choice(
                  commaList($.with_item),
                  alias($._reference_item, $.with_item),
                ),
              ),
            ),
            separated($.with_item),
          ),
        ),
      ),
    with_item: ($) =>
      seq(
        field("value", $._expression),
        optional(seq(keyword($, "as"), field("target", $._target))),
      ),
    _reference_item: ($) =>
      prec(
        1,
        field(
          "value",
          choice(
            $._reference,
            alias($._grouped_reference, $.parenthesized_expression),
          ),
        ),
      ),
    try_statement: ($) =>
      prec.right(
        seq(
          $._try_header,
          field("body", alias($._try_suite, $.suite)),
          optional($._outer_line_start),
          choice(
            seq($._clause_start, $.finally_clause),
            seq(
              choice(
                repeat1(
                  seq(
                    $._clause_start,
                    choice($.except_clause, $.default_except_clause),
                  ),
                ),
                repeat1(seq($._clause_start, $.except_group_clause)),
              ),
              elsePart($),
              optional(seq($._clause_start, $.finally_clause)),
            ),
          ),
        ),
      ),
    _try_header: ($) => header($, "try"),
    finally_clause: ($) => seq($._finally_header, body($)),
    _finally_header: ($) => header($, "finally"),
    default_except_clause: ($) => seq($._default_except_header, body($)),
    _default_except_header: ($) => header($, "except"),
    except_clause: ($) => seq($._except_header, body($)),
    _except_header: ($) => header($, "except", $._exception_spec),
    except_group_clause: ($) => seq($._except_group_header, body($)),
    _except_group_header: ($) => header($, "except", "*", $._exception_spec),
    _exception_spec: ($) =>
      seq(
        field("type", $._expression),
        choice(
          seq(repeat($._next_exception), optional(",")),
          seq(keyword($, "as"), field("name", $._binding_name)),
        ),
      ),
    _next_exception: ($) => seq(",", field("type", $._expression)),
    function_definition: ($) => seq($._function_header, body($)),
    _function_header: ($) =>
      seq(
        $._function_prototype,
        optional(
          seq(alias($._arrow, "->"), field("return_type", $._expression)),
        ),
        ":",
      ),
    _function_prototype: ($) =>
      seq(
        $._function_start,
        parens($, optional(field("parameters", $.parameters))),
      ),
    _function_start: ($) =>
      seq(
        optional(keyword($, "async")),
        keyword($, "def"),
        field("name", $._binding_name),
        optional($.type_parameters),
      ),
    class_definition: ($) => seq($._class_header, body($)),
    _class_header: ($) =>
      header(
        $,
        "class",
        field("name", $._binding_name),
        optional($.type_parameters),
        optional(field("bases", $.argument_list)),
      ),
    decorated_definition: ($) =>
      seq(
        repeat1(seq($.decorator, $._line_end, $._line_start)),
        field("definition", choice($.function_definition, $.class_definition)),
      ),
    decorator: ($) => seq("@", $._named_expression),
    match_statement: ($) =>
      block($, $._match_start, $.case_clause, $._first_case),
    _match_header: ($) =>
      header(
        $,
        "match",
        field("subject", choice($._named_expression, $.subject_list)),
      ),
    _match_start: ($) => blockStart($, "_match_start", $._match_header),
    _first_case: ($) => seq($._match_start, $.case_clause, $._next_line),
    subject_list: ($) => tupleItems($._star_named_expression),
    case_clause: ($) => seq($._case_header, body($)),
    _case_header: ($) =>
      header(
        $,
        "case",
        field("pattern", choice($._pattern, $.open_sequence_pattern)),
        optional(seq(keyword($, "if"), field("guard", $._named_expression))),
      ),
    _pattern: ($) => choice($.as_pattern, $._or_pattern),
    as_pattern: ($) =>
      seq(
        field("pattern", $._or_pattern),
        keyword($, "as"),
        field("target", $.capture_pattern),
      ),
    _or_pattern: ($) => choice($.or_pattern, $._closed_pattern),
    or_pattern: ($) =>
      seq($._closed_pattern, repeat1(seq("|", $._closed_pattern))),
    _closed_pattern: ($) =>
      choice(
        $.literal_pattern,
        $.capture_pattern,
        $.wildcard_pattern,
        $.value_pattern,
        $.group_pattern,
        $.sequence_pattern,
        $.mapping_pattern,
        $.class_pattern,
      ),
    group_pattern: ($) => parens($, $._pattern),
    capture_pattern: ($) => $._capture_name,
    wildcard_pattern: ($) => alias($._underscore, "_"),
    literal_pattern: ($) =>
      choice(
        $.boolean,
        keyword($, "None", $.none),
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
      seq($._capture_name, repeat1(seq(".", $._binding_name))),
    _key_attribute: ($) =>
      seq($._binding_name, repeat1(seq(".", $._binding_name))),
    star_pattern: ($) =>
      seq("*", choice($.capture_pattern, $.wildcard_pattern)),
    _sequence_item: ($) => choice($._pattern, $.star_pattern),
    open_sequence_pattern: ($) => tupleItems($._sequence_item),
    sequence_pattern: ($) =>
      choice(
        parens($, optional($.open_sequence_pattern)),
        brackets($, optional(commaList($._sequence_item))),
      ),
    mapping_pattern: ($) =>
      braces(
        $,
        optional(
          choice(
            commaList($.key_pattern),
            seq(leading($.key_pattern, $.rest_pattern), optional(",")),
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
    class_pattern: ($) =>
      seq(
        field("class", choice($._capture_name, $.value_pattern)),
        parens(
          $,
          optional(
            choice(
              commaList($._pattern),
              leading($._pattern, commaList($.keyword_pattern)),
            ),
          ),
        ),
      ),
    keyword_pattern: ($) =>
      seq(field("name", $._binding_name), "=", field("pattern", $._pattern)),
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
        numericEscape($, $._octal_escape, "\\", token.immediate(/[0-7]{1,3}/)),
        numericEscape($, $._hex_escape, "\\x", $._hex_escape_digits),
        numericEscape($, $._short_escape, "\\u", $._short_escape_digits),
        numericEscape($, $._long_escape, "\\U", $._long_escape_digits),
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
        optional(alias($._debug_equal, "=")),
        optional($.conversion),
        optional($.format_spec),
        alias($._field_close, "}"),
      ),
    conversion: ($) =>
      seq(alias($._conversion_start, "!"), field("name", $.conversion_name)),
    format_spec: ($) =>
      seq(
        alias($._format_colon, ":"),
        repeat(interpolatedParts($, $.format_text)),
      ),
    ...signatureRules(true),
    ...signatureRules(false),
    comment: ($) =>
      seq(
        // Recovery begins a comment with an empty token.
        optional($._comment_start),
        alias($._comment_start, $.comment_marker),
        optional($.comment_content),
        $._comment_end,
      ),
  },
});
