// SPDX-License-Identifier: Apache-2.0
#include <isoline/wit/Parser.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/wit/Ast.hpp>
#include <isoline/wit/Lexer.hpp>
#include <isoline/wit/Tokens.hpp>
#include <isoline/wit/Version.hpp>
#include <isoline/wit/WitError.hpp>
#include <isoline/wit/WitLimits.hpp>

namespace isoline::wit
{

namespace
{

    using ast::TypeExpressionId;
    using ast::TypeExpressionKind;

    /// The keywords that name a primitive type.
    constexpr auto PrimitiveTypeRows = std::to_array<std::string_view>(
        { "bool", "s8", "s16", "s32", "s64", "u8", "u16", "u32", "u64", "f32", "f64", "char", "string" });

    /// A keyword that opens a type expression with parameters, and what it opens.
    struct TypeConstructorRow
    {
        std::string_view keyword; ///< The keyword.
        TypeExpressionKind kind;  ///< The expression it opens.
    };

    /// The keywords that open a type expression other than a primitive or a name.
    constexpr auto TypeConstructorRows = std::to_array<TypeConstructorRow>({
        { .keyword = "list", .kind = TypeExpressionKind::List },
        { .keyword = "option", .kind = TypeExpressionKind::Option },
        { .keyword = "result", .kind = TypeExpressionKind::Result },
        { .keyword = "tuple", .kind = TypeExpressionKind::Tuple },
        { .keyword = "future", .kind = TypeExpressionKind::Future },
        { .keyword = "stream", .kind = TypeExpressionKind::Stream },
        { .keyword = "own", .kind = TypeExpressionKind::Own },
        { .keyword = "borrow", .kind = TypeExpressionKind::Borrow },
        { .keyword = "map", .kind = TypeExpressionKind::Map },
        { .keyword = "error-context", .kind = TypeExpressionKind::ErrorContext },
    });

    /// Whether a type expression's parameters may be left out altogether: `result`, `future`, `stream`.
    [[nodiscard]] constexpr bool parametersAreOptional(TypeExpressionKind kind) noexcept
    {
        return kind == TypeExpressionKind::Result || kind == TypeExpressionKind::Future
               || kind == TypeExpressionKind::Stream;
    }

    /// A keyword that starts a type definition, and what it defines.
    struct TypeDefinitionRow
    {
        std::string_view keyword;     ///< The keyword.
        ast::TypeDefinitionKind kind; ///< What it defines.
    };

    /// The keywords that start a type definition.
    constexpr auto TypeDefinitionRows = std::to_array<TypeDefinitionRow>({
        { .keyword = "type", .kind = ast::TypeDefinitionKind::Alias },
        { .keyword = "record", .kind = ast::TypeDefinitionKind::Record },
        { .keyword = "variant", .kind = ast::TypeDefinitionKind::Variant },
        { .keyword = "enum", .kind = ast::TypeDefinitionKind::Enum },
        { .keyword = "flags", .kind = ast::TypeDefinitionKind::Flags },
        { .keyword = "resource", .kind = ast::TypeDefinitionKind::Resource },
    });

    /// The world items an `import` or `export` makes, by form.
    struct ExternRow
    {
        std::string_view keyword;          ///< `import` or `export`.
        ast::WorldItemKind path;           ///< `keyword path;`.
        ast::WorldItemKind namedInterface; ///< `keyword name: interface { … }`.
        ast::WorldItemKind namedFunction;  ///< `keyword name: func(…);`.
        ast::WorldItemKind namedPath;      ///< `keyword name: path;`.
    };

    constexpr auto ExternRows = std::to_array<ExternRow>({
        { .keyword = "import",
          .path = ast::WorldItemKind::ImportPath,
          .namedInterface = ast::WorldItemKind::ImportNamedInterface,
          .namedFunction = ast::WorldItemKind::ImportNamedFunction,
          .namedPath = ast::WorldItemKind::ImportNamedPath },
        { .keyword = "export",
          .path = ast::WorldItemKind::ExportPath,
          .namedInterface = ast::WorldItemKind::ExportNamedInterface,
          .namedFunction = ast::WorldItemKind::ExportNamedFunction,
          .namedPath = ast::WorldItemKind::ExportNamedPath },
    });

    /// Whether a token is the punctuation @p spelling.
    [[nodiscard]] bool isPunctuation(Token const& token, std::string_view spelling) noexcept
    {
        return token.kind == TokenKind::Punctuation && token.text == spelling;
    }

    /// Whether a token is the keyword @p spelling.
    [[nodiscard]] bool isKeywordToken(Token const& token, std::string_view spelling) noexcept
    {
        return token.kind == TokenKind::Keyword && token.text == spelling;
    }

    /// Whether a token is an identifier, plain or written with `%`.
    [[nodiscard]] bool isIdentifier(Token const& token) noexcept
    {
        return token.kind == TokenKind::Identifier || token.kind == TokenKind::ExplicitIdentifier;
    }

    /// The length of a fixed-length list: WIT.md's `uint`, `[1-9][0-9]*`, that fits 32 bits.
    /// @param token The token after the list's `,`.
    /// @return The length, or nothing when the token is no such integer.
    [[nodiscard]] std::optional<uint32_t> fixedLengthOf(Token const& token) noexcept
    {
        if (token.kind != TokenKind::Integer || token.text.front() == '0')
            return std::nullopt;
        auto value = uint64_t { 0 };
        for (auto const digit: token.text)
        {
            value = (value * 10) + static_cast<uint64_t>(digit - '0');
            if (value > std::numeric_limits<uint32_t>::max())
                return std::nullopt;
        }
        return static_cast<uint32_t>(value);
    }

    /// Whether a type expression's parameters follow it.
    enum class Opens : uint8_t
    {
        No,  ///< The expression is complete.
        Yes, ///< Its parameters follow, up to its `>`.
    };

    /// Where a `package` declaration stands in its file.
    enum class PackagePlace : uint8_t
    {
        Later, ///< After an item: only a nested package may follow.
        First, ///< Before every item: the file's own package, or a nested one.
    };

    /// What closing a type expression's parameter list leads to.
    enum class AfterParameter : uint8_t
    {
        AnotherParameter, ///< The expression takes another parameter: parse it.
        Closed,           ///< The expression is complete.
    };

    /// The recursive-descent parser of one file, its type expressions parsed with an explicit stack.
    /// Every item of WIT is nested at most a fixed number of levels deep (package, interface or world,
    /// resource, function), so only type expressions need one.
    class Parser
    {
      public:
        Parser(Lexer lexer, std::string_view file, WitLimits const& limits):
            _lexer { std::move(lexer) },
            _limits { limits },
            _document { .file = std::string { file },
                        .package = std::nullopt,
                        .items = {},
                        .nestedPackages = {},
                        .typeExpressions = {},
                        .itemCount = 0 }
        {
        }

        [[nodiscard]] WitResult<ast::Document> parse()
        {
            auto place = PackagePlace::First;
            while (true)
            {
                auto const token = peek(0);
                if (!token)
                    return std::unexpected { token.error() };
                if (token->kind == TokenKind::End)
                    break;
                if (isKeywordToken(*token, "package"))
                {
                    if (auto parsed = parsePackage(place); !parsed)
                        return std::unexpected { std::move(parsed.error()) };
                }
                else if (auto parsed = parsePackageItem(_document.items); !parsed)
                    return std::unexpected { std::move(parsed.error()) };
                place = PackagePlace::Later;
            }
            _document.itemCount = static_cast<uint32_t>(_items);
            return std::move(_document);
        }

      private:
        // ---- tokens -------------------------------------------------------------------------------

        /// The token @p index places ahead, lexed in ordinary mode. Doc comments are collected, not
        /// returned. Never look past an `@`: the token after it may be a Version.
        [[nodiscard]] WitResult<Token> peek(std::size_t index)
        {
            while (_lookaheadCount <= index)
            {
                auto token = _lexer.next(LexMode::Ordinary);
                if (!token)
                    return std::unexpected { std::move(token.error()) };
                if (token->kind == TokenKind::DocComment)
                {
                    if (!_pendingDocs.empty())
                        _pendingDocs += '\n';
                    _pendingDocs += token->text;
                    continue;
                }
                _lookahead.at(_lookaheadCount++) = *token;
            }
            return _lookahead.at(index);
        }

        /// Consumes the next token.
        [[nodiscard]] WitResult<Token> take()
        {
            auto token = peek(0);
            if (!token)
                return token;
            std::ranges::move(_lookahead | std::views::drop(1), _lookahead.begin());
            --_lookaheadCount;
            return token;
        }

        /// Drops the next token, which peek() has read.
        void advance() noexcept
        {
            std::ranges::move(_lookahead | std::views::drop(1), _lookahead.begin());
            --_lookaheadCount;
        }

        /// Consumes the next token as a version, which must not have been peeked.
        [[nodiscard]] WitResult<Version> takeVersion()
        {
            auto token = _lexer.next(LexMode::Version);
            if (!token)
                return std::unexpected { std::move(token.error()) };
            if (token->kind != TokenKind::Version)
                return std::unexpected { _lexer.errorAt(WitErrorCode::InvalidVersion,
                                                        token->position.offset) };
            auto version = parseVersion(token->text);
            if (!version)
                return std::unexpected { _lexer.errorAt(
                    WitErrorCode::InvalidVersion, token->position.offset, std::string { token->text }) };
            return version;
        }

        /// The error of an unexpected token.
        [[nodiscard]] WitError unexpected(Token const& token, std::string_view expected)
        {
            auto const found = token.kind == TokenKind::End ? std::string { "end of file" }
                                                            : "`" + std::string { token.text } + "`";
            return _lexer.errorAt(WitErrorCode::UnexpectedToken,
                                  token.position.offset,
                                  "expected " + std::string { expected } + ", found " + found);
        }

        /// Consumes the punctuation @p spelling, or fails.
        [[nodiscard]] WitResult<Token> expectPunctuation(std::string_view spelling)
        {
            auto token = take();
            if (!token)
                return token;
            if (!isPunctuation(*token, spelling))
                return std::unexpected { unexpected(*token, "`" + std::string { spelling } + "`") };
            return token;
        }

        /// Consumes the keyword @p spelling, or fails.
        [[nodiscard]] WitResult<Token> expectKeyword(std::string_view spelling)
        {
            auto token = take();
            if (!token)
                return token;
            if (!isKeywordToken(*token, spelling))
                return std::unexpected { unexpected(*token, "`" + std::string { spelling } + "`") };
            return token;
        }

        /// Consumes an identifier, or fails.
        /// @return The identifier's name, without a `%`.
        [[nodiscard]] WitResult<Token> expectIdentifier()
        {
            auto token = take();
            if (!token)
                return token;
            if (!isIdentifier(*token))
                return std::unexpected { unexpected(*token, "an identifier") };
            return token;
        }

        /// Consumes the punctuation @p spelling when it is next.
        /// @return Whether it was there.
        [[nodiscard]] WitResult<bool> eatPunctuation(std::string_view spelling)
        {
            auto const token = peek(0);
            if (!token)
                return std::unexpected { token.error() };
            if (!isPunctuation(*token, spelling))
                return false;
            return take().transform([](Token const&) { return true; });
        }

        /// Takes the doc comments collected since the last item.
        [[nodiscard]] std::string takeDocs() { return std::exchange(_pendingDocs, std::string {}); }

        /// Counts one syntax node against WitLimits::maxItems.
        [[nodiscard]] WitResult<void> countItem(text::SourcePosition position)
        {
            if (++_items > _limits.maxItems)
                return std::unexpected { _lexer.errorAt(WitErrorCode::TooManyItems, position.offset) };
            return {};
        }

        // ---- names, paths and gates ---------------------------------------------------------------

        /// `namespace:name@version?`, after `package`.
        [[nodiscard]] WitResult<PackageName> parsePackageName()
        {
            auto packageNamespace = expectIdentifier();
            if (!packageNamespace)
                return std::unexpected { std::move(packageNamespace.error()) };
            if (auto colon = expectPunctuation(":"); !colon)
                return std::unexpected { std::move(colon.error()) };
            auto name = expectIdentifier();
            if (!name)
                return std::unexpected { std::move(name.error()) };
            auto package = PackageName { .packageNamespace = std::string { packageNamespace->text },
                                         .name = std::string { name->text },
                                         .version = std::nullopt };
            auto at = eatPunctuation("@");
            if (!at)
                return std::unexpected { std::move(at.error()) };
            if (*at)
            {
                auto version = takeVersion();
                if (!version)
                    return std::unexpected { std::move(version.error()) };
                package.version = std::move(*version);
            }
            return package;
        }

        /// `name`, or `namespace:package/name@version?`.
        [[nodiscard]] WitResult<ast::UsePath> parseUsePath()
        {
            auto first = expectIdentifier();
            if (!first)
                return std::unexpected { std::move(first.error()) };
            auto path = ast::UsePath { .package = std::nullopt,
                                       .name = std::string { first->text },
                                       .position = first->position };
            auto colon = eatPunctuation(":");
            if (!colon)
                return std::unexpected { std::move(colon.error()) };
            if (!*colon)
                return path;
            auto packageName = expectIdentifier();
            if (!packageName)
                return std::unexpected { std::move(packageName.error()) };
            if (auto slash = expectPunctuation("/"); !slash)
                return std::unexpected { std::move(slash.error()) };
            auto name = expectIdentifier();
            if (!name)
                return std::unexpected { std::move(name.error()) };
            path.package = PackageName { .packageNamespace = std::move(path.name),
                                         .name = std::string { packageName->text },
                                         .version = std::nullopt };
            path.name = std::string { name->text };
            auto at = eatPunctuation("@");
            if (!at)
                return std::unexpected { std::move(at.error()) };
            if (*at)
            {
                auto version = takeVersion();
                if (!version)
                    return std::unexpected { std::move(version.error()) };
                path.package->version = std::move(*version);
            }
            return path;
        }

        /// The gate items before an item: `@since(version = v)`, `@unstable(feature = f)` and
        /// `@deprecated(version = v)`, the last only beside one of the others.
        [[nodiscard]] WitResult<Gate> parseGate()
        {
            auto gate = Gate {};
            auto gateStart = std::optional<text::SourcePosition> {};
            while (true)
            {
                auto const at = peek(0);
                if (!at)
                    return std::unexpected { at.error() };
                if (!isPunctuation(*at, "@"))
                    break;
                gateStart = gateStart.value_or(at->position);
                advance();
                auto const name = expectIdentifier();
                if (!name)
                    return std::unexpected { name.error() };
                auto const invalid = [&] {
                    return _lexer.errorAt(
                        WitErrorCode::InvalidGate, name->position.offset, std::string { name->text });
                };
                auto const field = name->text == "unstable" ? std::string_view { "feature" }
                                                            : std::string_view { "version" };
                if (auto open = expectPunctuation("("); !open)
                    return std::unexpected { std::move(open.error()) };
                auto const fieldName = expectIdentifier();
                if (!fieldName)
                    return std::unexpected { fieldName.error() };
                if (fieldName->text != field)
                    return std::unexpected { unexpected(*fieldName, "`" + std::string { field } + "`") };
                if (auto equals = expectPunctuation("="); !equals)
                    return std::unexpected { std::move(equals.error()) };
                if (name->text == "unstable")
                {
                    auto const feature = expectIdentifier();
                    if (!feature)
                        return std::unexpected { feature.error() };
                    if (gate.kind != GateKind::None)
                        return std::unexpected { invalid() };
                    gate.kind = GateKind::Unstable;
                    gate.feature = std::string { feature->text };
                }
                else if (name->text == "since" || name->text == "deprecated")
                {
                    auto version = takeVersion();
                    if (!version)
                        return std::unexpected { std::move(version.error()) };
                    if (name->text == "since")
                    {
                        if (gate.kind != GateKind::None)
                            return std::unexpected { invalid() };
                        gate.kind = GateKind::Since;
                        gate.since = std::move(*version);
                    }
                    else
                    {
                        if (gate.deprecated)
                            return std::unexpected { invalid() };
                        gate.deprecated = std::move(*version);
                    }
                }
                else
                    return std::unexpected { invalid() };
                if (auto close = expectPunctuation(")"); !close)
                    return std::unexpected { std::move(close.error()) };
            }
            if (gate.deprecated && gate.kind == GateKind::None)
                return std::unexpected { _lexer.errorAt(
                    WitErrorCode::InvalidGate, gateStart->offset, "deprecated") };
            return gate;
        }

        // ---- type expressions ---------------------------------------------------------------------

        /// Adds a type expression to the document.
        [[nodiscard]] WitResult<TypeExpressionId> addTypeExpression(ast::TypeExpression expression)
        {
            if (auto counted = countItem(expression.position); !counted)
                return std::unexpected { std::move(counted.error()) };
            _document.typeExpressions.push_back(std::move(expression));
            return static_cast<TypeExpressionId>(_document.typeExpressions.size() - 1);
        }

        /// What follows a parameter of the open expression @p open: another parameter, or its `>`.
        [[nodiscard]] WitResult<AfterParameter> afterParameter(TypeExpressionId open)
        {
            auto const next = peek(0);
            if (!next)
                return std::unexpected { next.error() };
            auto& expression = _document.typeExpressions[open];
            auto const comma = isPunctuation(*next, ",");
            switch (expression.kind)
            {
                case TypeExpressionKind::List:
                    if (comma)
                    {
                        advance();
                        auto const length = take();
                        if (!length)
                            return std::unexpected { length.error() };
                        auto const value = fixedLengthOf(*length);
                        if (!value)
                            return std::unexpected { unexpected(*length,
                                                                "a list length from 1 to 2^32 - 1") };
                        expression.fixedLength = value;
                    }
                    break;
                case TypeExpressionKind::Result:
                    if (comma && expression.resultShape == ast::ResultShape::OkOnly)
                    {
                        advance();
                        expression.resultShape = ast::ResultShape::OkAndError;
                        return AfterParameter::AnotherParameter;
                    }
                    break;
                case TypeExpressionKind::Tuple:
                    if (comma)
                    {
                        advance();
                        auto const close = peek(0);
                        if (!close)
                            return std::unexpected { close.error() };
                        if (!isPunctuation(*close, ">"))
                            return AfterParameter::AnotherParameter;
                    }
                    break;
                case TypeExpressionKind::Map:
                    if (expression.children.size() == 1)
                    {
                        if (auto separator = expectPunctuation(","); !separator)
                            return std::unexpected { std::move(separator.error()) };
                        return AfterParameter::AnotherParameter;
                    }
                    break;
                case TypeExpressionKind::Option:
                case TypeExpressionKind::Future:
                case TypeExpressionKind::Stream:
                case TypeExpressionKind::Primitive:
                case TypeExpressionKind::Named:
                case TypeExpressionKind::Own:
                case TypeExpressionKind::Borrow:
                case TypeExpressionKind::ErrorContext: break;
            }
            if (auto close = expectPunctuation(">"); !close)
                return std::unexpected { std::move(close.error()) };
            return AfterParameter::Closed;
        }

        /// Reads the `<` of a type expression and what precedes its first parameter: an own or borrow
        /// handle's whole `<name>`, or a result's `_,`.
        /// @return Whether the expression is open, its parameters to be parsed; a handle is complete.
        [[nodiscard]] WitResult<Opens> openParameters(ast::TypeExpression& expression)
        {
            if (auto less = expectPunctuation("<"); !less)
                return std::unexpected { std::move(less.error()) };
            if (expression.kind == TypeExpressionKind::Own || expression.kind == TypeExpressionKind::Borrow)
            {
                auto const resource = expectIdentifier();
                if (!resource)
                    return std::unexpected { resource.error() };
                expression.name = std::string { resource->text };
                return expectPunctuation(">").transform([](Token const&) { return Opens::No; });
            }
            if (expression.kind != TypeExpressionKind::Result)
                return Opens::Yes;
            expression.resultShape = ast::ResultShape::OkOnly;
            auto underscore = eatPunctuation("_");
            if (!underscore)
                return std::unexpected { std::move(underscore.error()) };
            if (*underscore)
            {
                if (auto comma = expectPunctuation(","); !comma)
                    return std::unexpected { std::move(comma.error()) };
                expression.resultShape = ast::ResultShape::ErrorOnly;
            }
            return Opens::Yes;
        }

        /// One type expression (WIT.md's `ty`), with an explicit stack of the expressions whose
        /// parameters are being parsed.
        [[nodiscard]] WitResult<TypeExpressionId> parseType()
        {
            auto open = std::vector<TypeExpressionId> {};
            while (true)
            {
                auto const token = take();
                if (!token)
                    return std::unexpected { token.error() };
                auto expression = ast::TypeExpression { .kind = TypeExpressionKind::Named,
                                                        .name = {},
                                                        .children = {},
                                                        .fixedLength = std::nullopt,
                                                        .resultShape = ast::ResultShape::Empty,
                                                        .position = token->position };
                auto opens = Opens::No;
                if (isIdentifier(*token))
                    expression.name = std::string { token->text };
                else if (token->kind == TokenKind::Keyword
                         && std::ranges::contains(PrimitiveTypeRows, token->text))
                {
                    expression.kind = TypeExpressionKind::Primitive;
                    expression.name = std::string { token->text };
                }
                else if (auto const row = std::ranges::find(
                             TypeConstructorRows, token->text, &TypeConstructorRow::keyword);
                         token->kind == TokenKind::Keyword && row != TypeConstructorRows.end())
                {
                    expression.kind = row->kind;
                    auto const next = peek(0);
                    if (!next)
                        return std::unexpected { next.error() };
                    auto const takesParameters = isPunctuation(*next, "<")
                                                 || (row->kind != TypeExpressionKind::ErrorContext
                                                     && !parametersAreOptional(row->kind));
                    if (takesParameters)
                    {
                        auto opened = openParameters(expression);
                        if (!opened)
                            return std::unexpected { std::move(opened.error()) };
                        opens = *opened;
                    }
                }
                else
                    return std::unexpected { unexpected(*token, "a type") };

                if (opens == Opens::Yes && open.size() >= _limits.maxTypeNesting)
                    return std::unexpected { _lexer.errorAt(WitErrorCode::NestingTooDeep,
                                                            token->position.offset) };
                auto value = addTypeExpression(std::move(expression));
                if (!value)
                    return value;
                if (opens == Opens::Yes)
                {
                    open.push_back(*value);
                    continue;
                }
                // A complete expression: it is a parameter of the innermost open one, which may close in
                // turn, and so on outwards.
                auto parsed = *value;
                while (true)
                {
                    if (open.empty())
                        return parsed;
                    auto const parent = open.back();
                    _document.typeExpressions[parent].children.push_back(parsed);
                    auto const after = afterParameter(parent);
                    if (!after)
                        return std::unexpected { after.error() };
                    if (*after == AfterParameter::AnotherParameter)
                        break;
                    open.pop_back();
                    parsed = parent;
                }
            }
        }

        // ---- functions and type definitions -------------------------------------------------------

        /// `( name: ty, … )`, with an optional trailing comma.
        [[nodiscard]] WitResult<std::vector<ast::NamedType>> parseParameters()
        {
            if (auto open = expectPunctuation("("); !open)
                return std::unexpected { std::move(open.error()) };
            auto params = std::vector<ast::NamedType> {};
            while (true)
            {
                auto close = eatPunctuation(")");
                if (!close)
                    return std::unexpected { std::move(close.error()) };
                if (*close)
                    return params;
                auto name = expectIdentifier();
                if (!name)
                    return std::unexpected { std::move(name.error()) };
                if (auto counted = countItem(name->position); !counted)
                    return std::unexpected { std::move(counted.error()) };
                if (auto colon = expectPunctuation(":"); !colon)
                    return std::unexpected { std::move(colon.error()) };
                auto type = parseType();
                if (!type)
                    return std::unexpected { std::move(type.error()) };
                params.push_back(ast::NamedType { .name = std::string { name->text },
                                                  .type = *type,
                                                  .docs = takeDocs(),
                                                  .position = name->position });
                auto const next = peek(0);
                if (!next)
                    return std::unexpected { next.error() };
                if (isPunctuation(*next, ","))
                    advance();
                else if (!isPunctuation(*next, ")"))
                    return std::unexpected { unexpected(*next, "`,` or `)`") };
            }
        }

        /// `-> ty`, or nothing.
        [[nodiscard]] WitResult<std::optional<TypeExpressionId>> parseResult()
        {
            auto arrow = eatPunctuation("->");
            if (!arrow)
                return std::unexpected { std::move(arrow.error()) };
            if (!*arrow)
                return std::nullopt;
            return parseType().transform([](TypeExpressionId id) { return std::optional { id }; });
        }

        /// `async? func (params) (-> ty)? ;`, after `name:` and, for a static function, `static`.
        [[nodiscard]] WitResult<void> parseFunctionType(ast::Function& function)
        {
            auto const first = peek(0);
            if (!first)
                return std::unexpected { first.error() };
            if (isKeywordToken(*first, "async"))
            {
                advance();
                function.asyncness = ast::Asyncness::Async;
            }
            if (auto func = expectKeyword("func"); !func)
                return std::unexpected { std::move(func.error()) };
            auto params = parseParameters();
            if (!params)
                return std::unexpected { std::move(params.error()) };
            function.params = std::move(*params);
            auto result = parseResult();
            if (!result)
                return std::unexpected { std::move(result.error()) };
            function.result = *result;
            if (auto semicolon = expectPunctuation(";"); !semicolon)
                return std::unexpected { std::move(semicolon.error()) };
            return {};
        }

        /// `name: async? func …;` (or, in a resource, `name: static async? func …;`).
        [[nodiscard]] WitResult<ast::Function> parseFunction(Gate gate, ast::FunctionKind kind)
        {
            auto name = expectIdentifier();
            if (!name)
                return std::unexpected { std::move(name.error()) };
            if (auto counted = countItem(name->position); !counted)
                return std::unexpected { std::move(counted.error()) };
            auto function = ast::Function { .name = std::string { name->text },
                                            .kind = kind,
                                            .asyncness = ast::Asyncness::Sync,
                                            .params = {},
                                            .result = std::nullopt,
                                            .gate = std::move(gate),
                                            .docs = takeDocs(),
                                            .position = name->position };
            if (auto colon = expectPunctuation(":"); !colon)
                return std::unexpected { std::move(colon.error()) };
            if (kind == ast::FunctionKind::Method)
            {
                auto const isStatic = peek(0);
                if (!isStatic)
                    return std::unexpected { isStatic.error() };
                if (isKeywordToken(*isStatic, "static"))
                {
                    advance();
                    function.kind = ast::FunctionKind::Static;
                }
            }
            if (auto parsed = parseFunctionType(function); !parsed)
                return std::unexpected { std::move(parsed.error()) };
            return function;
        }

        /// A resource's body, after its `{`: gated methods, static functions and constructors, to `}`.
        [[nodiscard]] WitResult<void> parseResourceBody(ast::TypeDefinition& resource)
        {
            while (true)
            {
                auto close = eatPunctuation("}");
                if (!close)
                    return std::unexpected { std::move(close.error()) };
                if (*close)
                {
                    _pendingDocs.clear();
                    return {};
                }
                auto gate = parseGate();
                if (!gate)
                    return std::unexpected { std::move(gate.error()) };
                auto const next = peek(0);
                if (!next)
                    return std::unexpected { next.error() };
                if (isKeywordToken(*next, "constructor"))
                {
                    advance();
                    if (auto counted = countItem(next->position); !counted)
                        return std::unexpected { std::move(counted.error()) };
                    auto constructor = ast::Function { .name = "constructor",
                                                       .kind = ast::FunctionKind::Constructor,
                                                       .asyncness = ast::Asyncness::Sync,
                                                       .params = {},
                                                       .result = std::nullopt,
                                                       .gate = std::move(*gate),
                                                       .docs = takeDocs(),
                                                       .position = next->position };
                    auto params = parseParameters();
                    if (!params)
                        return std::unexpected { std::move(params.error()) };
                    constructor.params = std::move(*params);
                    auto result = parseResult();
                    if (!result)
                        return std::unexpected { std::move(result.error()) };
                    constructor.result = *result;
                    if (auto semicolon = expectPunctuation(";"); !semicolon)
                        return std::unexpected { std::move(semicolon.error()) };
                    resource.functions.push_back(std::move(constructor));
                    continue;
                }
                auto function = parseFunction(std::move(*gate), ast::FunctionKind::Method);
                if (!function)
                    return std::unexpected { std::move(function.error()) };
                resource.functions.push_back(std::move(*function));
            }
        }

        /// The comma-separated items of a record, variant, enum or flags body, after its `{`, to `}`.
        template <typename Item>
        [[nodiscard]] WitResult<std::vector<Item>> parseList(auto&& parseItem)
        {
            auto items = std::vector<Item> {};
            while (true)
            {
                auto close = eatPunctuation("}");
                if (!close)
                    return std::unexpected { std::move(close.error()) };
                if (*close)
                    return items;
                auto item = parseItem();
                if (!item)
                    return std::unexpected { std::move(item.error()) };
                items.push_back(std::move(*item));
                auto const next = peek(0);
                if (!next)
                    return std::unexpected { next.error() };
                if (isPunctuation(*next, ","))
                    advance();
                else if (!isPunctuation(*next, "}"))
                    return std::unexpected { unexpected(*next, "`,` or `}`") };
            }
        }

        /// A case of a variant (with an optional payload) or of an enum or flags type (without).
        [[nodiscard]] WitResult<ast::Case> parseCase(ast::TypeDefinitionKind kind)
        {
            auto name = expectIdentifier();
            if (!name)
                return std::unexpected { std::move(name.error()) };
            if (auto counted = countItem(name->position); !counted)
                return std::unexpected { std::move(counted.error()) };
            auto item = ast::Case { .name = std::string { name->text },
                                    .type = std::nullopt,
                                    .docs = takeDocs(),
                                    .position = name->position };
            if (kind != ast::TypeDefinitionKind::Variant)
                return item;
            auto open = eatPunctuation("(");
            if (!open)
                return std::unexpected { std::move(open.error()) };
            if (!*open)
                return item;
            auto type = parseType();
            if (!type)
                return std::unexpected { std::move(type.error()) };
            item.type = *type;
            if (auto close = expectPunctuation(")"); !close)
                return std::unexpected { std::move(close.error()) };
            return item;
        }

        /// A record field: `name: ty`.
        [[nodiscard]] WitResult<ast::NamedType> parseField()
        {
            auto name = expectIdentifier();
            if (!name)
                return std::unexpected { std::move(name.error()) };
            if (auto counted = countItem(name->position); !counted)
                return std::unexpected { std::move(counted.error()) };
            if (auto colon = expectPunctuation(":"); !colon)
                return std::unexpected { std::move(colon.error()) };
            auto type = parseType();
            if (!type)
                return std::unexpected { std::move(type.error()) };
            return ast::NamedType { .name = std::string { name->text },
                                    .type = *type,
                                    .docs = takeDocs(),
                                    .position = name->position };
        }

        /// A type definition, from its keyword (one of TypeDefinitionRows) on.
        [[nodiscard]] WitResult<ast::TypeDefinition> parseTypeDefinition(Gate gate,
                                                                         ast::TypeDefinitionKind kind)
        {
            advance(); // The keyword, which the caller has seen.
            auto name = expectIdentifier();
            if (!name)
                return std::unexpected { std::move(name.error()) };
            if (auto counted = countItem(name->position); !counted)
                return std::unexpected { std::move(counted.error()) };
            auto definition = ast::TypeDefinition { .kind = kind,
                                                    .name = std::string { name->text },
                                                    .target = std::nullopt,
                                                    .fields = {},
                                                    .cases = {},
                                                    .functions = {},
                                                    .gate = std::move(gate),
                                                    .docs = takeDocs(),
                                                    .position = name->position };
            switch (kind)
            {
                case ast::TypeDefinitionKind::Alias: {
                    if (auto equals = expectPunctuation("="); !equals)
                        return std::unexpected { std::move(equals.error()) };
                    auto target = parseType();
                    if (!target)
                        return std::unexpected { std::move(target.error()) };
                    definition.target = *target;
                    if (auto semicolon = expectPunctuation(";"); !semicolon)
                        return std::unexpected { std::move(semicolon.error()) };
                    return definition;
                }
                case ast::TypeDefinitionKind::Resource: {
                    auto semicolon = eatPunctuation(";");
                    if (!semicolon)
                        return std::unexpected { std::move(semicolon.error()) };
                    if (*semicolon)
                        return definition;
                    if (auto open = expectPunctuation("{"); !open)
                        return std::unexpected { std::move(open.error()) };
                    if (auto body = parseResourceBody(definition); !body)
                        return std::unexpected { std::move(body.error()) };
                    return definition;
                }
                case ast::TypeDefinitionKind::Record: {
                    if (auto open = expectPunctuation("{"); !open)
                        return std::unexpected { std::move(open.error()) };
                    auto fields = parseList<ast::NamedType>([this] { return parseField(); });
                    if (!fields)
                        return std::unexpected { std::move(fields.error()) };
                    definition.fields = std::move(*fields);
                    return definition;
                }
                case ast::TypeDefinitionKind::Variant:
                case ast::TypeDefinitionKind::Enum:
                case ast::TypeDefinitionKind::Flags: {
                    if (auto open = expectPunctuation("{"); !open)
                        return std::unexpected { std::move(open.error()) };
                    auto cases = parseList<ast::Case>([this, kind] { return parseCase(kind); });
                    if (!cases)
                        return std::unexpected { std::move(cases.error()) };
                    definition.cases = std::move(*cases);
                    return definition;
                }
            }
            return definition;
        }

        /// `use path.{name (as name)?, …};`, from its `use` on.
        [[nodiscard]] WitResult<ast::Use> parseUse(Gate gate)
        {
            auto const keyword = take();
            if (!keyword)
                return std::unexpected { keyword.error() };
            if (auto counted = countItem(keyword->position); !counted)
                return std::unexpected { std::move(counted.error()) };
            auto path = parseUsePath();
            if (!path)
                return std::unexpected { std::move(path.error()) };
            if (auto dot = expectPunctuation("."); !dot)
                return std::unexpected { std::move(dot.error()) };
            if (auto open = expectPunctuation("{"); !open)
                return std::unexpected { std::move(open.error()) };
            auto names = parseList<ast::UseName>([this]() -> WitResult<ast::UseName> {
                auto name = expectIdentifier();
                if (!name)
                    return std::unexpected { std::move(name.error()) };
                if (auto counted = countItem(name->position); !counted)
                    return std::unexpected { std::move(counted.error()) };
                auto use = ast::UseName { .name = std::string { name->text },
                                          .as = std::nullopt,
                                          .position = name->position };
                auto const as = peek(0);
                if (!as)
                    return std::unexpected { as.error() };
                if (!isKeywordToken(*as, "as"))
                    return use;
                advance();
                auto local = expectIdentifier();
                if (!local)
                    return std::unexpected { std::move(local.error()) };
                use.as = std::string { local->text };
                return use;
            });
            if (!names)
                return std::unexpected { std::move(names.error()) };
            if (auto semicolon = expectPunctuation(";"); !semicolon)
                return std::unexpected { std::move(semicolon.error()) };
            _pendingDocs.clear();
            return ast::Use { .path = std::move(*path),
                              .names = std::move(*names),
                              .as = std::nullopt,
                              .gate = std::move(gate),
                              .position = keyword->position };
        }

        /// The items of an interface, after its `{`, to `}`.
        [[nodiscard]] WitResult<void> parseInterfaceBody(ast::Interface& interface)
        {
            while (true)
            {
                auto close = eatPunctuation("}");
                if (!close)
                    return std::unexpected { std::move(close.error()) };
                if (*close)
                {
                    _pendingDocs.clear();
                    return {};
                }
                auto gate = parseGate();
                if (!gate)
                    return std::unexpected { std::move(gate.error()) };
                auto const next = peek(0);
                if (!next)
                    return std::unexpected { next.error() };
                if (isKeywordToken(*next, "use"))
                {
                    auto use = parseUse(std::move(*gate));
                    if (!use)
                        return std::unexpected { std::move(use.error()) };
                    interface.uses.push_back(std::move(*use));
                }
                else if (auto const row =
                             std::ranges::find(TypeDefinitionRows, next->text, &TypeDefinitionRow::keyword);
                         next->kind == TokenKind::Keyword && row != TypeDefinitionRows.end())
                {
                    auto definition = parseTypeDefinition(std::move(*gate), row->kind);
                    if (!definition)
                        return std::unexpected { std::move(definition.error()) };
                    interface.types.push_back(std::move(*definition));
                }
                else if (isIdentifier(*next))
                {
                    auto function = parseFunction(std::move(*gate), ast::FunctionKind::Freestanding);
                    if (!function)
                        return std::unexpected { std::move(function.error()) };
                    interface.functions.push_back(std::move(*function));
                }
                else
                    return std::unexpected { unexpected(*next, "an interface item") };
            }
        }

        /// `interface name { … }`, from its `interface` on.
        [[nodiscard]] WitResult<ast::Interface> parseInterface(Gate gate)
        {
            advance();
            auto name = expectIdentifier();
            if (!name)
                return std::unexpected { std::move(name.error()) };
            if (auto counted = countItem(name->position); !counted)
                return std::unexpected { std::move(counted.error()) };
            auto interface = ast::Interface { .name = std::string { name->text },
                                              .uses = {},
                                              .types = {},
                                              .functions = {},
                                              .gate = std::move(gate),
                                              .docs = takeDocs(),
                                              .position = name->position };
            if (auto open = expectPunctuation("{"); !open)
                return std::unexpected { std::move(open.error()) };
            if (auto body = parseInterfaceBody(interface); !body)
                return std::unexpected { std::move(body.error()) };
            return interface;
        }

        // ---- worlds -------------------------------------------------------------------------------

        /// `import …` or `export …`, from its keyword on.
        [[nodiscard]] WitResult<void> parseExtern(ast::WorldItem& item, ExternRow const& row)
        {
            advance();
            auto const first = peek(0);
            if (!first)
                return std::unexpected { first.error() };
            auto const second = peek(1);
            if (!second)
                return std::unexpected { second.error() };
            // `keyword name: …` or `keyword namespace:package/name…`: told apart by what follows the colon.
            auto named = false;
            if (isIdentifier(*first) && isPunctuation(*second, ":"))
            {
                auto const third = peek(2);
                if (!third)
                    return std::unexpected { third.error() };
                named = true;
                if (isIdentifier(*third))
                {
                    auto const fourth = peek(3);
                    if (!fourth)
                        return std::unexpected { fourth.error() };
                    named = !isPunctuation(*fourth, "/");
                }
            }
            if (!named)
            {
                item.kind = row.path;
                auto path = parseUsePath();
                if (!path)
                    return std::unexpected { std::move(path.error()) };
                item.path = std::move(*path);
                return expectPunctuation(";").transform([](Token const&) {});
            }
            auto const name = take();
            if (!name)
                return std::unexpected { name.error() };
            item.name = std::string { name->text };
            advance(); // The colon.
            auto const form = peek(0);
            if (!form)
                return std::unexpected { form.error() };
            if (isKeywordToken(*form, "interface"))
            {
                advance();
                item.kind = row.namedInterface;
                item.inlineInterface = ast::Interface { .name = {},
                                                        .uses = {},
                                                        .types = {},
                                                        .functions = {},
                                                        .gate = {},
                                                        .docs = {},
                                                        .position = form->position };
                if (auto open = expectPunctuation("{"); !open)
                    return std::unexpected { std::move(open.error()) };
                return parseInterfaceBody(*item.inlineInterface);
            }
            if (isKeywordToken(*form, "func") || isKeywordToken(*form, "async"))
            {
                item.kind = row.namedFunction;
                item.function = ast::Function { .name = item.name,
                                                .kind = ast::FunctionKind::Freestanding,
                                                .asyncness = ast::Asyncness::Sync,
                                                .params = {},
                                                .result = std::nullopt,
                                                .gate = {},
                                                .docs = {},
                                                .position = name->position };
                return parseFunctionType(*item.function);
            }
            item.kind = row.namedPath;
            auto path = parseUsePath();
            if (!path)
                return std::unexpected { std::move(path.error()) };
            item.path = std::move(*path);
            return expectPunctuation(";").transform([](Token const&) {});
        }

        /// `include path;` or `include path with { name as name, … }`, from its `include` on.
        [[nodiscard]] WitResult<void> parseInclude(ast::WorldItem& item)
        {
            advance();
            item.kind = ast::WorldItemKind::Include;
            auto path = parseUsePath();
            if (!path)
                return std::unexpected { std::move(path.error()) };
            item.path = std::move(*path);
            auto const with = peek(0);
            if (!with)
                return std::unexpected { with.error() };
            if (!isKeywordToken(*with, "with"))
                return expectPunctuation(";").transform([](Token const&) {});
            advance();
            if (auto open = expectPunctuation("{"); !open)
                return std::unexpected { std::move(open.error()) };
            auto renames = parseList<ast::IncludeRename>([this]() -> WitResult<ast::IncludeRename> {
                auto from = expectIdentifier();
                if (!from)
                    return std::unexpected { std::move(from.error()) };
                if (auto counted = countItem(from->position); !counted)
                    return std::unexpected { std::move(counted.error()) };
                if (auto as = expectKeyword("as"); !as)
                    return std::unexpected { std::move(as.error()) };
                auto to = expectIdentifier();
                if (!to)
                    return std::unexpected { std::move(to.error()) };
                return ast::IncludeRename { .from = std::string { from->text },
                                            .to = std::string { to->text },
                                            .position = from->position };
            });
            if (!renames)
                return std::unexpected { std::move(renames.error()) };
            item.includeRenames = std::move(*renames);
            return {};
        }

        /// `world name { … }`, from its `world` on.
        [[nodiscard]] WitResult<ast::World> parseWorld(Gate gate)
        {
            advance();
            auto name = expectIdentifier();
            if (!name)
                return std::unexpected { std::move(name.error()) };
            if (auto counted = countItem(name->position); !counted)
                return std::unexpected { std::move(counted.error()) };
            auto world = ast::World { .name = std::string { name->text },
                                      .items = {},
                                      .gate = std::move(gate),
                                      .docs = takeDocs(),
                                      .position = name->position };
            if (auto open = expectPunctuation("{"); !open)
                return std::unexpected { std::move(open.error()) };
            while (true)
            {
                auto close = eatPunctuation("}");
                if (!close)
                    return std::unexpected { std::move(close.error()) };
                if (*close)
                {
                    _pendingDocs.clear();
                    return world;
                }
                auto itemGate = parseGate();
                if (!itemGate)
                    return std::unexpected { std::move(itemGate.error()) };
                auto const next = peek(0);
                if (!next)
                    return std::unexpected { next.error() };
                if (auto counted = countItem(next->position); !counted)
                    return std::unexpected { std::move(counted.error()) };
                auto item = ast::WorldItem { .kind = ast::WorldItemKind::ImportPath,
                                             .name = {},
                                             .path = std::nullopt,
                                             .inlineInterface = std::nullopt,
                                             .function = std::nullopt,
                                             .use = std::nullopt,
                                             .type = std::nullopt,
                                             .includeRenames = {},
                                             .gate = std::move(*itemGate),
                                             .docs = takeDocs(),
                                             .position = next->position };
                auto parsed = WitResult<void> {};
                if (auto const externRow = std::ranges::find(ExternRows, next->text, &ExternRow::keyword);
                    next->kind == TokenKind::Keyword && externRow != ExternRows.end())
                    parsed = parseExtern(item, *externRow);
                else if (isKeywordToken(*next, "include"))
                    parsed = parseInclude(item);
                else if (isKeywordToken(*next, "use"))
                {
                    item.kind = ast::WorldItemKind::Use;
                    auto use = parseUse(item.gate);
                    if (!use)
                        return std::unexpected { std::move(use.error()) };
                    item.use = std::move(*use);
                }
                else if (auto const row =
                             std::ranges::find(TypeDefinitionRows, next->text, &TypeDefinitionRow::keyword);
                         next->kind == TokenKind::Keyword && row != TypeDefinitionRows.end())
                {
                    item.kind = ast::WorldItemKind::Type;
                    auto definition = parseTypeDefinition(item.gate, row->kind);
                    if (!definition)
                        return std::unexpected { std::move(definition.error()) };
                    item.name = definition->name;
                    item.type = std::move(*definition);
                }
                else
                    return std::unexpected { unexpected(*next, "a world item") };
                if (!parsed)
                    return std::unexpected { std::move(parsed.error()) };
                world.items.push_back(std::move(item));
            }
        }

        // ---- packages -----------------------------------------------------------------------------

        /// One item of a package: a top-level `use`, an interface or a world, with its gate.
        [[nodiscard]] WitResult<void> parsePackageItem(ast::PackageItems& items)
        {
            auto gate = parseGate();
            if (!gate)
                return std::unexpected { std::move(gate.error()) };
            auto const next = peek(0);
            if (!next)
                return std::unexpected { next.error() };
            if (isKeywordToken(*next, "interface"))
            {
                auto interface = parseInterface(std::move(*gate));
                if (!interface)
                    return std::unexpected { std::move(interface.error()) };
                items.interfaces.push_back(std::move(*interface));
                return {};
            }
            if (isKeywordToken(*next, "world"))
            {
                auto world = parseWorld(std::move(*gate));
                if (!world)
                    return std::unexpected { std::move(world.error()) };
                items.worlds.push_back(std::move(*world));
                return {};
            }
            if (isKeywordToken(*next, "use"))
            {
                // `use path (as name)?;`
                advance();
                if (auto counted = countItem(next->position); !counted)
                    return std::unexpected { std::move(counted.error()) };
                auto path = parseUsePath();
                if (!path)
                    return std::unexpected { std::move(path.error()) };
                auto use = ast::Use { .path = std::move(*path),
                                      .names = {},
                                      .as = std::nullopt,
                                      .gate = std::move(*gate),
                                      .position = next->position };
                auto const as = peek(0);
                if (!as)
                    return std::unexpected { as.error() };
                if (isKeywordToken(*as, "as"))
                {
                    advance();
                    auto local = expectIdentifier();
                    if (!local)
                        return std::unexpected { std::move(local.error()) };
                    use.as = std::string { local->text };
                }
                if (auto semicolon = expectPunctuation(";"); !semicolon)
                    return std::unexpected { std::move(semicolon.error()) };
                _pendingDocs.clear();
                items.topLevelUses.push_back(std::move(use));
                return {};
            }
            return std::unexpected { unexpected(*next, "`interface`, `world`, `use` or `package`") };
        }

        /// `package name;` (the file's own, first) or `package name { items }` (a nested one).
        [[nodiscard]] WitResult<void> parsePackage(PackagePlace place)
        {
            auto const keyword = take();
            if (!keyword)
                return std::unexpected { keyword.error() };
            auto docs = takeDocs();
            auto name = parsePackageName();
            if (!name)
                return std::unexpected { std::move(name.error()) };
            auto const next = take();
            if (!next)
                return std::unexpected { next.error() };
            if (isPunctuation(*next, ";") && place == PackagePlace::First)
            {
                _document.package = std::move(*name);
                return {};
            }
            if (!isPunctuation(*next, "{"))
                return std::unexpected { unexpected(*next,
                                                    place == PackagePlace::First ? "`;` or `{`" : "`{`") };
            auto nested = ast::NestedPackage {
                .name = std::move(*name), .items = {}, .docs = std::move(docs), .position = keyword->position
            };
            while (true)
            {
                auto close = eatPunctuation("}");
                if (!close)
                    return std::unexpected { std::move(close.error()) };
                if (*close)
                    break;
                if (auto item = parsePackageItem(nested.items); !item)
                    return std::unexpected { std::move(item.error()) };
            }
            _document.nestedPackages.push_back(std::move(nested));
            return {};
        }

        Lexer _lexer;                       ///< The tokens.
        WitLimits _limits;                  ///< The caps on what the document may cost.
        ast::Document _document;            ///< The document being built.
        std::array<Token, 4> _lookahead {}; ///< The tokens peeked but not taken, next first.
        std::size_t _lookaheadCount = 0;    ///< How many of _lookahead are peeked.
        std::string _pendingDocs;           ///< The doc comments read since the last item took them.
        uint64_t _items = 0;                ///< The syntax nodes built so far.
    };

} // namespace

WitResult<ast::Document> parseDocument(std::string_view file,
                                       std::string_view source,
                                       WitLimits const& limits)
{
    return Lexer::create(file, source, limits).and_then([&](Lexer lexer) {
        return Parser { std::move(lexer), file, limits }.parse();
    });
}

} // namespace isoline::wit
