#include "tree_sitter/alloc.h"
#include "tree_sitter/parser.h"

#include <assert.h>
#include <string.h>
#include <wctype.h>
#include <stdio.h>

enum TokenType {
    RAW_STRING_DELIMITER,
    RAW_STRING_CONTENT,
    MSL_MACRO_DEFINITION,
    MSL_MACRO_REPLACEMENT,
    MSL_MACRO_ADDRESS_SPACE,
    MSL_MACRO_FUNCTION_QUALIFIER,
    MSL_MACRO_STATEMENT,
};

/// The spec limits delimiters to 16 chars
#define MAX_DELIMITER_LENGTH 16
#define MAX_MACRO_NAME_LENGTH 64
#define MAX_STATEMENT_MACRO_STORAGE 512
#define MAX_FUNCTION_QUALIFIER_STORAGE 192

typedef struct {
    uint8_t delimiter_length;
    wchar_t delimiter[MAX_DELIMITER_LENGTH];

    bool has_address_space_macro;
    char address_space_macro[MAX_MACRO_NAME_LENGTH];

    bool has_function_qualifier_macro;
    char function_qualifier_macros[MAX_FUNCTION_QUALIFIER_STORAGE];
    uint16_t function_qualifier_bytes;

    bool has_statement_macro;
    char statement_macros[MAX_STATEMENT_MACRO_STORAGE];
    uint16_t statement_macro_bytes;

    bool has_pending_macro_definition;
    char pending_macro_name[MAX_MACRO_NAME_LENGTH];
} Scanner;

typedef struct {
    uint8_t delimiter_length;
    wchar_t delimiter[MAX_DELIMITER_LENGTH];

    uint8_t has_address_space_macro;
    char address_space_macro[MAX_MACRO_NAME_LENGTH];

    bool has_function_qualifier_macro;
    char function_qualifier_macros[MAX_FUNCTION_QUALIFIER_STORAGE];
    uint16_t function_qualifier_bytes;

    bool has_statement_macro;
    char statement_macros[MAX_STATEMENT_MACRO_STORAGE];
    uint16_t statement_macro_bytes;

    uint8_t has_pending_macro_definition;
    char pending_macro_name[MAX_MACRO_NAME_LENGTH];
} SerializedScanner;

static inline void advance(TSLexer *lexer) {
    lexer->advance(lexer, false);
}

static inline void skip(TSLexer *lexer) {
    lexer->advance(lexer, true);
}

static inline void reset(Scanner *scanner) {
    scanner->delimiter_length = 0;
    memset(scanner->delimiter, 0, sizeof scanner->delimiter);
}

/// Scan the raw string delimiter in R"delimiter(content)delimiter"
static bool scan_raw_string_delimiter(Scanner *scanner, TSLexer *lexer) {
    if (scanner->delimiter_length > 0) {
        // Closing delimiter: must exactly match the opening delimiter.
        for (int i = 0; i < scanner->delimiter_length; ++i) {
            if (lexer->lookahead != scanner->delimiter[i]) {
                return false;
            }

            advance(lexer);
        }

        reset(scanner);
        return true;
    }

    // Opening delimiter: record the d-char-sequence up to (
    for (;;) {
        if (
            scanner->delimiter_length >= MAX_DELIMITER_LENGTH ||
            lexer->eof(lexer) ||
            lexer->lookahead == '\\' ||
            iswspace(lexer->lookahead)
        ) {
            return false;
        }

        if (lexer->lookahead == '(') {
            return scanner->delimiter_length > 0;
        }

        scanner->delimiter[scanner->delimiter_length++] = lexer->lookahead;
        advance(lexer);
    }
}

/// Scan the raw string content in R"delimiter(content)delimiter"
static bool scan_raw_string_content(Scanner *scanner, TSLexer *lexer) {
    for (int delimiter_index = -1;;) {
        if (lexer->eof(lexer)) {
            lexer->mark_end(lexer);
            return true;
        }

        if (delimiter_index >= 0) {
            if (delimiter_index == scanner->delimiter_length) {
                if (lexer->lookahead == '"') {
                    return true;
                }

                delimiter_index = -1;
            } else {
                if (lexer->lookahead == scanner->delimiter[delimiter_index]) {
                    delimiter_index += 1;
                } else {
                    delimiter_index = -1;
                }
            }
        }

        if (delimiter_index == -1 && lexer->lookahead == ')') {
            lexer->mark_end(lexer);
            delimiter_index = 0;
        }

        advance(lexer);
    }
}

static bool is_macro_identifier_start(int32_t c) {
    return c == '_' ||
           (c >= 'A' && c <= 'Z') ||
           (c >= 'a' && c <= 'z');
}

static bool is_macro_identifier_char(int32_t c) {
    return is_macro_identifier_start(c) ||
           (c >= '0' && c <= '9');
}

/// Scan only the macro name:
///
/// #define TH thread
///         ^^
///
/// The replacement is handled separately.
static bool scan_macro_definition(Scanner *scanner, TSLexer *lexer) {

    while (lexer->lookahead == ' ' || lexer->lookahead == '\t') {
        skip(lexer);
    }

    if (!is_macro_identifier_start(lexer->lookahead)) {
        return false;
    }

    size_t length = 0;

    while (is_macro_identifier_char(lexer->lookahead)) {
        if (length < MAX_MACRO_NAME_LENGTH - 1) {
            scanner->pending_macro_name[length++] =
                (char)lexer->lookahead;
        }

        advance(lexer);
    }

    scanner->pending_macro_name[length] = '\0';
    scanner->has_pending_macro_definition = true;

    // The external token is only the macro name.
    lexer->mark_end(lexer);
    lexer->result_symbol = MSL_MACRO_DEFINITION;

    return true;
}

static bool register_function_qualifier_macro(
    Scanner *scanner,
    const char *name
) {
    size_t name_length = strlen(name);

    if (name_length == 0 || name_length >= MAX_MACRO_NAME_LENGTH) {
        return false;
    }

    size_t offset = 0;
    while (offset < scanner->function_qualifier_bytes) {
        const char *stored_name = scanner->function_qualifier_macros + offset;
        if (strcmp(stored_name, name) == 0) {
            return true;
        }
        offset += strlen(stored_name) + 1;
    }

    if (scanner->function_qualifier_bytes + name_length + 1 >
        MAX_FUNCTION_QUALIFIER_STORAGE) {
        return false;
    }

    memcpy(
        scanner->function_qualifier_macros + scanner->function_qualifier_bytes,
        name,
        name_length + 1
    );
    scanner->function_qualifier_bytes += (uint16_t)(name_length + 1);
    scanner->has_function_qualifier_macro = true;
    return true;
}

static bool scan_macro_function_qualifier(
    Scanner *scanner,
    TSLexer *lexer
) {

    if (!scanner->has_function_qualifier_macro) {
        return false;
    }

    while (
        lexer->lookahead == ' ' ||
        lexer->lookahead == '\t' ||
        lexer->lookahead == '\n' ||
        lexer->lookahead == '\r'
    ) {
        skip(lexer);
    }

    if (!is_macro_identifier_start(lexer->lookahead)) {
        return false;
    }

    char name[MAX_MACRO_NAME_LENGTH];
    size_t length = 0;

    while (is_macro_identifier_char(lexer->lookahead)) {
        if (length >= MAX_MACRO_NAME_LENGTH - 1) {
            return false;
        }
        name[length++] = (char)lexer->lookahead;
        advance(lexer);
    }

    name[length] = '\0';

    size_t offset = 0;
    while (offset < scanner->function_qualifier_bytes) {
        const char *stored_name = scanner->function_qualifier_macros + offset;
        if (strcmp(stored_name, name) == 0) {
            lexer->mark_end(lexer);
            lexer->result_symbol = MSL_MACRO_FUNCTION_QUALIFIER;
            return true;
        }
        offset += strlen(stored_name) + 1;
    }

    return false;
}

static bool register_statement_macro(Scanner *scanner, const char *name) {
    size_t name_length = strlen(name);

    if (name_length == 0 || name_length >= MAX_MACRO_NAME_LENGTH) {
        return false;
    }

    // Avoid storing the same macro name more than once.
    size_t offset = 0;
    while (offset < scanner->statement_macro_bytes) {
        const char *stored_name = scanner->statement_macros + offset;
        if (strcmp(stored_name, name) == 0) {
            return true;
        }
        offset += strlen(stored_name) + 1;
    }

    if (scanner->statement_macro_bytes + name_length + 1 >
        MAX_STATEMENT_MACRO_STORAGE) {
        return false;
    }

    memcpy(
        scanner->statement_macros + scanner->statement_macro_bytes,
        name,
        name_length + 1
    );
    scanner->statement_macro_bytes += (uint16_t)(name_length + 1);
    scanner->has_statement_macro = true;
    return true;
}

static bool statement_macro_known(Scanner *scanner, const char *name) {
    size_t offset = 0;
    while (offset < scanner->statement_macro_bytes) {
        const char *stored = scanner->statement_macros + offset;
        if (strcmp(stored, name) == 0) return true;
        offset += strlen(stored) + 1;
    }
    return false;
}

static bool replacement_is_statement_macro_chain(Scanner *scanner, const char *text) {
    bool any = false;
    size_t i = 0;
    while (text[i]) {
        while (text[i] == ' ' || text[i] == '\t') i++;
        if (!text[i]) break;

        char word[MAX_MACRO_NAME_LENGTH];
        size_t n = 0;
        while (is_macro_identifier_char((unsigned char)text[i])) {
            if (n >= MAX_MACRO_NAME_LENGTH - 1) return false;
            word[n++] = text[i++];
        }
        if (n == 0) return false;   // something that isn't an identifier
        word[n] = '\0';

        if (!statement_macro_known(scanner, word)) return false;
        any = true;
    }
    return any;
}

static bool scan_macro_statement_definition(
    Scanner *scanner,
    TSLexer *lexer
) {
    if (!scanner->has_pending_macro_definition) {
        return false;
    }

    while (
        lexer->lookahead == ' ' ||
        lexer->lookahead == '\t'
    ) {
        skip(lexer);
    }

    // Inspect the whole macro replacement once. We cannot backtrack in an
    // external scanner, so non-statement replacements are emitted as the
    // normal MSL_MACRO_REPLACEMENT token from this same scan.
    bool saw_semicolon = false;
    bool saw_identifier = false;
    bool finished_identifier = false;
    bool single_identifier = true;
    char replacement_word[MAX_MACRO_NAME_LENGTH] = {0};
    char replacement_text[256] = {0};
    size_t replacement_text_length = 0;
    size_t replacement_length = 0;

    while (!lexer->eof(lexer)) {
        if (
            lexer->lookahead == '\n' ||
            lexer->lookahead == '\r'
        ) {
            break;
        }

        if (
            lexer->lookahead != '\\' &&
            replacement_text_length < sizeof(replacement_text) - 1
        ) {
            replacement_text[replacement_text_length++] =
                (char)lexer->lookahead;
        }

        if (lexer->lookahead == ';') {
            saw_semicolon = true;
        }

        if (lexer->lookahead == '\\') {
            single_identifier = false;
            advance(lexer);

            if (lexer->lookahead == '\r') {
                advance(lexer);

                if (lexer->lookahead == '\n') {
                    advance(lexer);
                }

                continue;
            }

            if (lexer->lookahead == '\n') {
                advance(lexer);
                continue;
            }

            continue;
        }

        if (!saw_identifier) {
            if (is_macro_identifier_char(lexer->lookahead)) {
                if (replacement_length < MAX_MACRO_NAME_LENGTH - 1) {
                    replacement_word[replacement_length++] =
                        (char)lexer->lookahead;
                } else {
                    single_identifier = false;
                }
                saw_identifier = true;
                advance(lexer);
                continue;
            }

            single_identifier = false;
        } else if (!finished_identifier) {
            if (is_macro_identifier_char(lexer->lookahead)) {
                if (replacement_length < MAX_MACRO_NAME_LENGTH - 1) {
                    replacement_word[replacement_length++] =
                        (char)lexer->lookahead;
                } else {
                    single_identifier = false;
                }
                advance(lexer);
                continue;
            }

            if (iswspace(lexer->lookahead)) {
                finished_identifier = true;
                advance(lexer);
                continue;
            }

            single_identifier = false;
        } else if (!iswspace(lexer->lookahead)) {
            single_identifier = false;
        }

        advance(lexer);
    }

    replacement_word[replacement_length] = '\0';
    replacement_text[replacement_text_length] = '\0';

    // Statement-like object macros are registered for later use-site scans.
    if (saw_semicolon) {
        register_statement_macro(scanner, scanner->pending_macro_name);
    } else if (replacement_is_statement_macro_chain(scanner, replacement_text)) {
        register_statement_macro(scanner, scanner->pending_macro_name);
    } else if (single_identifier && saw_identifier) {
        // Preserve the existing special handling for one-word macro aliases
        // such as `#define TH thread` and `#define V vertex`.
        if (
            strcmp(replacement_word, "fragment") == 0 ||
            strcmp(replacement_word, "kernel") == 0 ||
            strcmp(replacement_word, "vertex") == 0
        ) {
            register_function_qualifier_macro(
                scanner,
                scanner->pending_macro_name
            );
        } else if (
            strcmp(replacement_word, "constant") == 0 ||
            strcmp(replacement_word, "device") == 0 ||
            strcmp(replacement_word, "thread") == 0 ||
            strcmp(replacement_word, "threadgroup") == 0
        ) {
            strcpy(
                scanner->address_space_macro,
                scanner->pending_macro_name
            );
            scanner->has_address_space_macro = true;
        } else if (strcmp(replacement_word, "return") == 0) {
            register_statement_macro(
                scanner,
                scanner->pending_macro_name
            );
        }
    }

    scanner->has_pending_macro_definition = false;
    scanner->pending_macro_name[0] = '\0';

    lexer->mark_end(lexer);

    if (saw_semicolon) {
        lexer->result_symbol = MSL_MACRO_STATEMENT;
    } else {
        lexer->result_symbol = MSL_MACRO_REPLACEMENT;
    }

    return true;
}

static bool scan_macro_statement_use(
    Scanner *scanner,
    TSLexer *lexer
) {

    if (!scanner->has_statement_macro) {
        return false;
    }

    while (
        lexer->lookahead == ' ' ||
        lexer->lookahead == '\t' ||
        lexer->lookahead == '\n' ||
        lexer->lookahead == '\r'
    ) {
        skip(lexer);
    }

    if (!is_macro_identifier_start(lexer->lookahead)) {
        return false;
    }

    // Capture the identifier at the current use site.
    char name[MAX_MACRO_NAME_LENGTH];
    size_t length = 0;

    while (is_macro_identifier_char(lexer->lookahead)) {
        if (length >= MAX_MACRO_NAME_LENGTH - 1) {
            return false;
        }

        name[length++] = (char)lexer->lookahead;
        advance(lexer);
    }

    name[length] = '\0';

    // Do not steal a normal function-like macro invocation.
    if (lexer->lookahead == '(') {
        return false;
    }

    // Match the captured name against the stored statement macros.
    size_t offset = 0;
    while (offset < scanner->statement_macro_bytes) {
        const char *stored_name = scanner->statement_macros + offset;
        if (strcmp(stored_name, name) == 0) {
            lexer->mark_end(lexer);
            lexer->result_symbol = MSL_MACRO_STATEMENT;
            return true;
        }
        offset += strlen(stored_name) + 1;
    }

    return false;
}

static bool scan_macro_statement(
    Scanner *scanner,
    TSLexer *lexer
) {
    if (scanner->has_pending_macro_definition) {
        return scan_macro_statement_definition(
            scanner,
            lexer
        );
    }

    return scan_macro_statement_use(
        scanner,
        lexer
    );
}

/// Recognize an address-space replacement:
///
/// thread
/// device
/// constant
/// threadgroup
///
/// This is only attempted after a macro name was scanned.
static bool scan_macro_replacement(Scanner *scanner, TSLexer *lexer) {

    if (!scanner->has_pending_macro_definition) {
        return false;
    }

    while (lexer->lookahead == ' ' || lexer->lookahead == '\t') {
        skip(lexer);
    }

    if (
    lexer->lookahead == '\\'
) {
    bool saw_semicolon = false;

    while (!lexer->eof(lexer)) {
        if (
            lexer->lookahead == '\n' ||
            lexer->lookahead == '\r'
        ) {
            break;
        }

        if (lexer->lookahead == ';') {
            saw_semicolon = true;
        }

        if (lexer->lookahead == '\\') {
            advance(lexer);

            if (lexer->lookahead == '\r') {
                advance(lexer);

                if (lexer->lookahead == '\n') {
                    advance(lexer);
                }

                continue;
            }

            if (lexer->lookahead == '\n') {
                advance(lexer);
                continue;
            }

            continue;
        }

        advance(lexer);
    }

    if (saw_semicolon) {
        register_statement_macro(
            scanner,
            scanner->pending_macro_name
        );
    }

    scanner->has_pending_macro_definition = false;
    scanner->pending_macro_name[0] = '\0';

    lexer->mark_end(lexer);
    lexer->result_symbol = MSL_MACRO_REPLACEMENT;

    return true;
}

if (
    lexer->lookahead != 'c' &&
    lexer->lookahead != 'd' &&
    lexer->lookahead != 't' &&
    lexer->lookahead != 'f' &&
    lexer->lookahead != 'k' &&
    lexer->lookahead != 'v'
) {
    scanner->has_pending_macro_definition = false;
    scanner->pending_macro_name[0] = '\0';
    return false;
}

    const char *replacement = NULL;

    if (lexer->lookahead == 'c') {
        replacement = "constant";
    } else if (lexer->lookahead == 'd') {
        replacement = "device";
    } else if (lexer->lookahead == 'f') {
        replacement = "fragment";
    } else if (lexer->lookahead == 'k') {
        replacement = "kernel";
    } else if (lexer->lookahead == 'v') {
        replacement = "vertex";
    } else {
        replacement = "thread";
    }

    size_t length = strlen(replacement);

    for (size_t i = 0; i < length; ++i) {
        if (lexer->lookahead != replacement[i]) {
            scanner->has_pending_macro_definition = false;
            scanner->pending_macro_name[0] = '\0';
            return false;
        }

        advance(lexer);
    }

    // If we matched "thread", check whether this is actually "threadgroup".
    if (
        strcmp(replacement, "thread") == 0 &&
        is_macro_identifier_char(lexer->lookahead)
    ) {
        const char *suffix = "group";

        for (size_t i = 0; i < 5; ++i) {
            if (lexer->lookahead != suffix[i]) {
                scanner->has_pending_macro_definition = false;
                scanner->pending_macro_name[0] = '\0';
                return false;
            }

            advance(lexer);
        }

        replacement = "threadgroup";
    }

    // The replacement must be a single word.
    // The replacement must be a single word.
if (
    is_macro_identifier_char(lexer->lookahead) ||
    (!lexer->eof(lexer) &&
     lexer->lookahead != '\n' &&
     lexer->lookahead != '\r')
) {
    scanner->has_pending_macro_definition = false;
    scanner->pending_macro_name[0] = '\0';
    return false;
}

if (
    strcmp(replacement, "fragment") == 0 ||
    strcmp(replacement, "kernel") == 0 ||
    strcmp(replacement, "vertex") == 0
) {
    register_function_qualifier_macro(
        scanner,
        scanner->pending_macro_name
    );
} else {
    strcpy(
        scanner->address_space_macro,
        scanner->pending_macro_name
    );

    scanner->has_address_space_macro = true;
}

    scanner->has_pending_macro_definition = false;
    scanner->pending_macro_name[0] = '\0';

    lexer->mark_end(lexer);
    lexer->result_symbol = MSL_MACRO_REPLACEMENT;

    (void)replacement;
    return true;
}

/// Recognize the stored macro name when it occurs where an MSL
/// address space is syntactically valid.
static bool scan_macro_address_space(
    Scanner *scanner,
    TSLexer *lexer
) {

    if (!scanner->has_address_space_macro) {
        return false;
    }

    while (lexer->lookahead == ' ' || lexer->lookahead == '\t') {
        skip(lexer);
    }

    if (!is_macro_identifier_start(lexer->lookahead)) {
        return false;
    }

    size_t length = 0;

    while (is_macro_identifier_char(lexer->lookahead)) {
        if (length >= MAX_MACRO_NAME_LENGTH - 1) {
            return false;
        }

        if (
            lexer->lookahead !=
            scanner->address_space_macro[length]
        ) {
            return false;
        }

        advance(lexer);
        length++;
    }

    if (scanner->address_space_macro[length] != '\0') {
        return false;
    }

    lexer->mark_end(lexer);
    lexer->result_symbol = MSL_MACRO_ADDRESS_SPACE;

    return true;
}

void *tree_sitter_msl_external_scanner_create() {
    Scanner *scanner =
        (Scanner *)ts_calloc(1, sizeof(Scanner));

    memset(scanner, 0, sizeof(Scanner));

    return scanner;
}

bool tree_sitter_msl_external_scanner_scan(
    void *payload,
    TSLexer *lexer,
    const bool *valid_symbols
) {
    Scanner *scanner = (Scanner *)payload;

    // Raw strings.
    if (
        valid_symbols[RAW_STRING_DELIMITER] &&
        valid_symbols[RAW_STRING_CONTENT]
    ) {
        return false;
    }

    if (valid_symbols[RAW_STRING_DELIMITER]) {
        lexer->result_symbol = RAW_STRING_DELIMITER;
        return scan_raw_string_delimiter(scanner, lexer);
    }

    if (valid_symbols[RAW_STRING_CONTENT]) {
        lexer->result_symbol = RAW_STRING_CONTENT;
        return scan_raw_string_content(scanner, lexer);
    }

    // Macro replacement must be checked before macro definition.
    // Statement macros must be checked before generic macro replacement.
    if (valid_symbols[MSL_MACRO_STATEMENT]) {
        if (scan_macro_statement(scanner, lexer)) {
            return true;
        }
    }

    // Macro replacement must be checked before macro definition.
    if (valid_symbols[MSL_MACRO_REPLACEMENT]) {
        return scan_macro_replacement(scanner, lexer);
    }

    // Macro alias at a use site.
    if (valid_symbols[MSL_MACRO_FUNCTION_QUALIFIER]) {
        if (scan_macro_function_qualifier(scanner, lexer)) {
            return true;
        }
    }

    if (valid_symbols[MSL_MACRO_ADDRESS_SPACE]) {
        return scan_macro_address_space(scanner, lexer);
    }

    // Macro definition name.
    if (valid_symbols[MSL_MACRO_DEFINITION]) {
        return scan_macro_definition(scanner, lexer);
    }

    return false;
}

unsigned tree_sitter_msl_external_scanner_serialize(
    void *payload,
    char *buffer
) {
    static_assert(
        sizeof(SerializedScanner) <=
        TREE_SITTER_SERIALIZATION_BUFFER_SIZE,
        "Serialized scanner state is too large!"
    );

    Scanner *scanner = (Scanner *)payload;

    SerializedScanner state = {
        .delimiter_length = scanner->delimiter_length,
        .has_address_space_macro =
            scanner->has_address_space_macro,
        .has_function_qualifier_macro =
            scanner->has_function_qualifier_macro,
        .function_qualifier_bytes =
            scanner->function_qualifier_bytes,
        .has_statement_macro =
            scanner->has_statement_macro,
        .statement_macro_bytes =
            scanner->statement_macro_bytes,
        .has_pending_macro_definition =
            scanner->has_pending_macro_definition,
    };

    memcpy(
        state.delimiter,
        scanner->delimiter,
        sizeof(scanner->delimiter)
    );

    memcpy(
        state.address_space_macro,
        scanner->address_space_macro,
        sizeof(scanner->address_space_macro)
    );

    memcpy(
        state.function_qualifier_macros,
        scanner->function_qualifier_macros,
        sizeof(scanner->function_qualifier_macros)
    );

    memcpy(
        state.statement_macros,
        scanner->statement_macros,
        sizeof(scanner->statement_macros)
    );

    memcpy(
        state.pending_macro_name,
        scanner->pending_macro_name,
        sizeof(scanner->pending_macro_name)
    );

    memcpy(buffer, &state, sizeof(state));

    return (unsigned)sizeof(state);
}

void tree_sitter_msl_external_scanner_deserialize(
    void *payload,
    const char *buffer,
    unsigned length
) {
    Scanner *scanner = (Scanner *)payload;

    memset(scanner, 0, sizeof(*scanner));

    if (length == 0) {
        return;
    }

    assert(
        length == sizeof(SerializedScanner) &&
        "Can't decode serialized scanner state!"
    );

    SerializedScanner state;
    memcpy(&state, buffer, sizeof(state));

    scanner->delimiter_length =
        state.delimiter_length;

    scanner->has_address_space_macro =
        state.has_address_space_macro;

    scanner->has_function_qualifier_macro =
        state.has_function_qualifier_macro;

    scanner->function_qualifier_bytes =
        state.function_qualifier_bytes;

    scanner->has_statement_macro =
        state.has_statement_macro;

    scanner->statement_macro_bytes =
        state.statement_macro_bytes;

    scanner->has_pending_macro_definition =
        state.has_pending_macro_definition;

    memcpy(
        scanner->delimiter,
        state.delimiter,
        sizeof(scanner->delimiter)
    );

    memcpy(
        scanner->address_space_macro,
        state.address_space_macro,
        sizeof(scanner->address_space_macro)
    );

    memcpy(
        scanner->function_qualifier_macros,
        state.function_qualifier_macros,
        sizeof(scanner->function_qualifier_macros)
    );

    memcpy(
        scanner->statement_macros,
        state.statement_macros,
        sizeof(scanner->statement_macros)
    );

    memcpy(
        scanner->pending_macro_name,
        state.pending_macro_name,
        sizeof(scanner->pending_macro_name)
    );
}

void tree_sitter_msl_external_scanner_destroy(void *payload) {
    Scanner *scanner = (Scanner *)payload;
    ts_free(scanner);
}