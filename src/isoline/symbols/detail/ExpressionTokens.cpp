// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/ExpressionTokens.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include <isoline/component/canonical/Unicode.hpp>
#include <isoline/json/Reader.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/symbols/detail/Characters.hpp>
#include <isoline/symbols/detail/ExpressionNumber.hpp>
#include <isoline/symbols/detail/ExpressionOperators.hpp>

namespace isoline::symbols::detail
{

namespace
{

    /// How much of a part an error quotes, in bytes.
    constexpr auto LongestQuote = std::size_t { 60 };

    constexpr auto LargestSigned = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());

    /// The prefix of a number in a base other than ten.
    struct BaseRow
    {
        std::string_view prefix;
        int base;
    };

    constexpr auto Bases = std::to_array<BaseRow>({
        { .prefix = "0x", .base = 16 },
        { .prefix = "0X", .base = 16 },
        { .prefix = "0o", .base = 8 },
        { .prefix = "0b", .base = 2 },
        { .prefix = "0B", .base = 2 },
    });

    /// Whether the letters of a suffix may be capitals.
    enum class SuffixCase : uint8_t
    {
        Exact,
        Any,
    };

    /// A type that C may give an integer.
    struct IntegerTypeRow
    {
        uint32_t rank;        ///< 0 for `int`, 1 for `long`, 2 for `long long`.
        IntegerType type;     ///< In a memory with addresses of 32 bits.
        IntegerType wideType; ///< In one of 64.
    };

    /// C's types in the order in which it tries them (C17, 6.4.4.1).
    constexpr auto IntegerTypes = std::to_array<IntegerTypeRow>({
        { .rank = 0, .type = IntegerType::Signed32, .wideType = IntegerType::Signed32 },
        { .rank = 0, .type = IntegerType::Unsigned32, .wideType = IntegerType::Unsigned32 },
        { .rank = 1, .type = IntegerType::Signed32, .wideType = IntegerType::Signed64 },
        { .rank = 1, .type = IntegerType::Unsigned32, .wideType = IntegerType::Unsigned64 },
        { .rank = 2, .type = IntegerType::Signed64, .wideType = IntegerType::Signed64 },
        { .rank = 2, .type = IntegerType::Unsigned64, .wideType = IntegerType::Unsigned64 },
    });

    /// Which of the types a suffix leaves.
    enum class SuffixSign : uint8_t
    {
        Unstated, ///< The signed ones, and those without a sign where the base is not ten.
        Signed,
        Unsigned,
    };

    constexpr auto LargestUnsigned = std::numeric_limits<uint64_t>::max();

    /// What may stand behind an integer. It has the first type of IntegerTypes that has at least the rank,
    /// fits the sign and holds the number.
    struct IntegerSuffixRow
    {
        std::string_view text;
        SuffixCase letters;
        uint32_t rank;
        SuffixSign sign;
        IntegerSuffix suffix = IntegerSuffix::Wide;
        uint64_t largest = LargestUnsigned; ///< The largest number it may stand behind.
    };

    // Rust's integers that are narrower than an `int` are one, as those of the guest are.
    constexpr auto IntegerSuffixes = std::to_array<IntegerSuffixRow>({
        // clang-format off
        { .text = "",      .letters = SuffixCase::Exact, .rank = 0, .sign = SuffixSign::Unstated, .suffix = IntegerSuffix::None },
        { .text = "u",     .letters = SuffixCase::Any,   .rank = 0, .sign = SuffixSign::Unsigned },
        { .text = "l",     .letters = SuffixCase::Any,   .rank = 1, .sign = SuffixSign::Unstated },
        { .text = "ul",    .letters = SuffixCase::Any,   .rank = 1, .sign = SuffixSign::Unsigned },
        { .text = "lu",    .letters = SuffixCase::Any,   .rank = 1, .sign = SuffixSign::Unsigned },
        { .text = "ll",    .letters = SuffixCase::Any,   .rank = 2, .sign = SuffixSign::Unstated },
        { .text = "ull",   .letters = SuffixCase::Any,   .rank = 2, .sign = SuffixSign::Unsigned },
        { .text = "llu",   .letters = SuffixCase::Any,   .rank = 2, .sign = SuffixSign::Unsigned },
        { .text = "i8",    .letters = SuffixCase::Exact, .rank = 0, .sign = SuffixSign::Signed, .suffix = IntegerSuffix::Signed8,   .largest = 0x7f },
        { .text = "u8",    .letters = SuffixCase::Exact, .rank = 0, .sign = SuffixSign::Signed, .suffix = IntegerSuffix::Unsigned8,   .largest = 0xff },
        { .text = "i16",   .letters = SuffixCase::Exact, .rank = 0, .sign = SuffixSign::Signed, .suffix = IntegerSuffix::Signed16,   .largest = 0x7fff },
        { .text = "u16",   .letters = SuffixCase::Exact, .rank = 0, .sign = SuffixSign::Signed, .suffix = IntegerSuffix::Unsigned16,   .largest = 0xffff },
        { .text = "i32",   .letters = SuffixCase::Exact, .rank = 0, .sign = SuffixSign::Signed,   .largest = 0x7fff'ffff },
        { .text = "u32",   .letters = SuffixCase::Exact, .rank = 0, .sign = SuffixSign::Unsigned, .largest = 0xffff'ffff },
        { .text = "isize", .letters = SuffixCase::Exact, .rank = 1, .sign = SuffixSign::Signed,   .largest = LargestSigned },
        { .text = "usize", .letters = SuffixCase::Exact, .rank = 1, .sign = SuffixSign::Unsigned },
        { .text = "i64",   .letters = SuffixCase::Exact, .rank = 2, .sign = SuffixSign::Signed,   .largest = LargestSigned },
        { .text = "u64",   .letters = SuffixCase::Exact, .rank = 2, .sign = SuffixSign::Unsigned },
        // clang-format on
    });

    [[nodiscard]] constexpr bool isUnsigned(IntegerType type) noexcept
    {
        return type == IntegerType::Unsigned32 || type == IntegerType::Unsigned64;
    }

    /// The largest number a type holds.
    [[nodiscard]] constexpr uint64_t largestOf(IntegerType type) noexcept
    {
        switch (type)
        {
            case IntegerType::Signed32: return 0x7fff'ffff;
            case IntegerType::Unsigned32: return 0xffff'ffff;
            case IntegerType::Signed64: return LargestSigned;
            case IntegerType::Unsigned64: break;
        }
        return LargestUnsigned;
    }

    /// The type of an integer.
    /// @param column IntegerTypeRow::type or wideType.
    [[nodiscard]] IntegerType typeOf(uint64_t bits,
                                     int base,
                                     IntegerSuffixRow const& suffix,
                                     IntegerType IntegerTypeRow::* column)
    {
        auto const row = std::ranges::find_if(IntegerTypes, [&](IntegerTypeRow const& candidate) {
            auto const type = candidate.*column;
            auto const fitsSign = suffix.sign == SuffixSign::Unstated
                                      ? base != 10 || !isUnsigned(type)
                                      : isUnsigned(type) == (suffix.sign == SuffixSign::Unsigned);
            return candidate.rank >= suffix.rank && fitsSign && bits <= largestOf(type);
        });
        // C has no type for a decimal number above the largest signed one, and compilers take this one.
        return row == IntegerTypes.end() ? IntegerType::Unsigned64 : (*row).*column;
    }

    struct RealSuffixRow
    {
        std::string_view text;
        RealPrecision precision;
    };

    constexpr auto RealSuffixes = std::to_array<RealSuffixRow>({
        { .text = "", .precision = RealPrecision::Unstated },
        { .text = "f64", .precision = RealPrecision::Double },
        { .text = "f", .precision = RealPrecision::Single },
        { .text = "F", .precision = RealPrecision::Single },
        { .text = "f32", .precision = RealPrecision::Single },
    });

    /// An escape of one letter.
    struct ShortEscapeRow
    {
        char letter;
        char32_t character;
    };

    constexpr auto ShortEscapes = std::to_array<ShortEscapeRow>({
        { .letter = 'n', .character = U'\n' },
        { .letter = 't', .character = U'\t' },
        { .letter = 'r', .character = U'\r' },
        { .letter = '0', .character = U'\0' },
        { .letter = '\\', .character = U'\\' },
        { .letter = '\'', .character = U'\'' },
        { .letter = '"', .character = U'"' },
    });

    /// A character that a person does not see in a name, pasted from a page.
    struct InvisibleRow
    {
        std::string_view character;
        std::string_view hint;
    };

    constexpr auto Invisible = std::to_array<InvisibleRow>({
        { .character = "\u00a0", .hint = "this is a no-break space, write a blank" },
        { .character = "\u2007", .hint = "this is a figure space, write a blank" },
        { .character = "\u202f", .hint = "this is a narrow no-break space, write a blank" },
        { .character = "\u200b", .hint = "this is a zero-width space, leave it out" },
        { .character = "\u2060", .hint = "this is a word joiner, leave it out" },
        { .character = "\ufeff", .hint = "this is a byte order mark, leave it out" },
    });

    /// The row of the invisible character that @p text begins with.
    [[nodiscard]] std::optional<InvisibleRow> invisibleAt(std::string_view text) noexcept
    {
        auto const row = std::ranges::find_if(
            Invisible,
            [text](std::string_view character) { return text.starts_with(character); },
            &InvisibleRow::character);
        return row == Invisible.end() ? std::nullopt : std::optional { *row };
    }

    /// The symbols that are no operator of OperatorTable. Its `[` is the one that `]` closes.
    constexpr auto Brackets = std::to_array<std::string_view>({ "(", ")", "]" });

    [[nodiscard]] constexpr bool isBlank(char character) noexcept
    {
        return character == ' ' || character == '\t' || character == '\n' || character == '\r';
    }

    [[nodiscard]] constexpr bool isDigit(char character) noexcept
    {
        return character >= '0' && character <= '9';
    }

    [[nodiscard]] constexpr char lowerCase(char character) noexcept
    {
        return character >= 'A' && character <= 'Z' ? static_cast<char>(character - 'A' + 'a') : character;
    }

    /// Whether a name may begin with a byte.
    [[nodiscard]] constexpr bool isLetter(char character) noexcept
    {
        auto const lower = lowerCase(character);
        return (lower >= 'a' && lower <= 'z') || character == '_' || static_cast<uint8_t>(character) >= 0x80;
    }

    [[nodiscard]] constexpr bool isLetterOrDigit(char character) noexcept
    {
        return isLetter(character) || isDigit(character);
    }

    [[nodiscard]] constexpr bool isDigitOf(char character, int base) noexcept
    {
        auto const lower = lowerCase(character);
        if (isDigit(character))
            return character - '0' < base;
        return lower >= 'a' && lower <= 'f' && lower - 'a' + 10 < base;
    }

    [[nodiscard]] constexpr bool isSeparator(char character) noexcept
    {
        return character == '\'' || character == '_';
    }

    /// Whether the character at @p index of @p text passes @p test; past the end none does.
    template <typename Test>
    [[nodiscard]] constexpr bool isAt(std::string_view text, std::size_t index, Test const& test)
    {
        return index < text.size() && test(text[index]);
    }

    /// The bytes of the character of UTF-8 that begins with @p first.
    [[nodiscard]] std::size_t lengthOfCharacter(char first) noexcept
    {
        return std::max<std::size_t>(1,
                                     static_cast<std::size_t>(std::countl_one(static_cast<uint8_t>(first))));
    }

    /// A number out of digits of @p base; nothing if there are none or it is beyond a uint64_t.
    [[nodiscard]] std::optional<uint64_t> numberOf(std::string_view digits, int base) noexcept
    {
        auto number = uint64_t { 0 };
        auto const [stop, error] =
            std::from_chars(digits.data(), digits.data() + digits.size(), number, base);
        return error == std::errc {} && stop == digits.data() + digits.size() ? std::optional { number }
                                                                              : std::nullopt;
    }

    /// The row of an integer's suffix.
    [[nodiscard]] std::optional<IntegerSuffixRow> suffixRowOf(std::string_view text)
    {
        auto const row = std::ranges::find_if(IntegerSuffixes, [text](IntegerSuffixRow const& candidate) {
            return std::ranges::equal(candidate.text, text, [&candidate](char expected, char given) {
                return expected == (candidate.letters == SuffixCase::Any ? lowerCase(given) : given);
            });
        });
        return row == IntegerSuffixes.end() ? std::nullopt : std::optional { *row };
    }

    /// The longest symbol @p text begins with, refused ones included; empty if it begins with none.
    [[nodiscard]] std::string_view symbolAt(std::string_view text) noexcept
    {
        auto longest = std::string_view {};
        auto const consider = [&](std::string_view symbol) {
            if (symbol.size() > longest.size() && text.starts_with(symbol))
                longest = symbol;
        };
        std::ranges::for_each(OperatorTable, consider, &OperatorRow::text);
        std::ranges::for_each(RefusedOperators, consider, &RefusedRow::text);
        std::ranges::for_each(Brackets, consider);
        return longest;
    }

} // namespace

std::string inBackquotes(std::string_view text)
{
    auto const isCut = text.size() > LongestQuote;
    if (isCut)
    {
        text = text.substr(0, LongestQuote + 1);
        // The first byte that is left out begins a character.
        while ((static_cast<uint8_t>(text.back()) & 0b1100'0000U) == 0b1000'0000U)
            text.remove_suffix(1);
        text.remove_suffix(1);
    }
    auto line = std::string { text };
    std::ranges::replace_if(line, isBlank, ' ');
    return std::format("`{}{}`", shownName(line), isCut ? "…" : "");
}

std::unexpected<ExpressionError> failure(ExpressionErrorCode code, TextRange range, std::string detail)
{
    return std::unexpected { ExpressionError { .code = code,
                                               .offset = range.begin,
                                               .length = range.end - range.begin,
                                               .detail = std::move(detail) } };
}

TextRange ExpressionTokens::rangeFrom(std::size_t begin) const noexcept
{
    return { .begin = static_cast<uint32_t>(begin), .end = static_cast<uint32_t>(_position) };
}

TextRange ExpressionTokens::here(std::size_t length) const noexcept
{
    return { .begin = static_cast<uint32_t>(_position),
             .end = static_cast<uint32_t>(std::min(_position + length, _text.size())) };
}

Token ExpressionTokens::tokenFrom(TokenKind kind, std::size_t begin) const noexcept
{
    auto const range = rangeFrom(begin);
    return { .kind = kind, .range = range, .text = partOf(_text, range) };
}

void ExpressionTokens::skipBlanks() noexcept
{
    while (isAt(_text, _position, isBlank))
        ++_position;
}

std::expected<Token, ExpressionError> ExpressionTokens::next(Token const& previous)
{
    skipBlanks();
    if (_position == _text.size() || (_end == ExpressionEnd::Brace && _text[_position] == '}'))
        return tokenFrom(TokenKind::End, _position);
    auto const first = _text[_position];
    if (invisibleAt(rest()))
        return refuseInvisible();
    if (isLetter(first) || isGlobalName(previous))
        return readName();
    // `1 000`
    if (isDigit(first) && previous.kind == TokenKind::Literal && isDigit(previous.text.front()))
    {
        auto const end = std::ranges::find_if_not(rest(), isLetterOrDigit);
        return failure(ExpressionErrorCode::MissingOperator,
                       here(static_cast<std::size_t>(std::ranges::distance(rest().begin(), end))),
                       "a blank ends a number");
    }
    if (isDigit(first))
        return previous.is(".") ? readTupleMember() : readNumber();
    if (first == '\'')
        return readCharacter();
    if (first == '"')
        return readString();
    return readSymbol(previous);
}

ExpressionTokens::Result ExpressionTokens::refuseInvisible() const
{
    auto const row = invisibleAt(rest()).value_or(InvisibleRow {});
    return failure(
        ExpressionErrorCode::UnknownCharacter, here(row.character.size()), std::string { row.hint });
}

bool ExpressionTokens::isGlobalName(Token const& previous) const noexcept
{
    if (!rest().starts_with("::") || !isAt(_text, _position + 2, isLetter))
        return false;
    // Behind a value, as in `ns ::x`, and behind a `.` it belongs to that.
    auto const isBehindValue = previous.kind == TokenKind::Name || previous.kind == TokenKind::Literal
                               || previous.is(")") || previous.is("]");
    // `Type<int>::x`
    auto const isBehindArguments = (previous.is(">") || previous.is(">>")) && previous.range.end == _position;
    return !isBehindValue && !isBehindArguments && !previous.is(".") && !previous.is("->");
}

ExpressionTokens::Result ExpressionTokens::readName()
{
    auto const begin = _position;
    if (rest().starts_with("::"))
        _position += 2;
    while (isAt(_text, _position, isLetterOrDigit) && !invisibleAt(rest()))
    {
        ++_position;
        if (rest().starts_with("::") && isAt(_text, _position + 2, isLetter))
            _position += 2;
    }
    return tokenFrom(TokenKind::Name, begin);
}

ExpressionTokens::Result ExpressionTokens::readSymbol(Token const& previous)
{
    auto const symbol = symbolAt(rest());
    if (symbol.empty())
    {
        auto const range = here(lengthOfCharacter(_text[_position]));
        return failure(ExpressionErrorCode::UnknownCharacter, range, inBackquotes(partOf(_text, range)));
    }
    auto const range = here(symbol.size());
    // `Type<int>::x` and Rust's `name::<T>`.
    auto const isBehindArguments = (previous.is(">") || previous.is(">>")) && previous.range.end == _position;
    if (symbol == "::"
        && (isBehindArguments || isAt(_text, range.end, [](char character) { return character == '<'; })))
        return failure(ExpressionErrorCode::TemplateArguments, range);
    if (symbol == "." && isAt(_text, range.end, isDigit))
    {
        // Behind a value it is the member of a tuple, `t.0`; else a number without its first digit.
        auto const isMember = previous.kind == TokenKind::Name || previous.is(")") || previous.is("]");
        if (!isMember)
            return failure(ExpressionErrorCode::InvalidNumber, range, "write a digit before the `.`");
    }
    auto const refused = std::ranges::find(RefusedOperators, symbol, &RefusedRow::text);
    if (refused != RefusedOperators.end())
        return failure(refused->code, range, std::string { refused->hint });
    _position += symbol.size();
    return tokenFrom(TokenKind::Symbol, range.begin);
}

ExpressionTokens::Result ExpressionTokens::readTupleMember()
{
    auto const begin = _position;
    while (isAt(_text, _position, isDigit))
        ++_position;
    auto const hasLeadingZero = _text[begin] == '0' && _position > begin + 1;
    if (!readSuffix().empty() || hasLeadingZero)
        return failure(ExpressionErrorCode::InvalidNumber,
                       rangeFrom(begin),
                       "a member of a tuple has a plain number, as in `t.0`");
    return tokenFrom(TokenKind::Name, begin);
}

std::string ExpressionTokens::readDigits(int base)
{
    auto const isOne = [base](char character) {
        return isDigitOf(character, base);
    };
    auto found = std::string {};
    while (isAt(_text, _position, isOne))
    {
        found.push_back(_text[_position]);
        ++_position;
        if (isAt(_text, _position, isSeparator) && isAt(_text, _position + 1, isOne))
            ++_position;
    }
    return found;
}

std::string_view ExpressionTokens::readSuffix() noexcept
{
    auto const begin = _position;
    // A separator that no digit follows is part of what is wrong with the number.
    if (isAt(_text, _position, isSeparator))
        ++_position;
    while (isAt(_text, _position, isLetterOrDigit) && !invisibleAt(rest()))
        ++_position;
    return partOf(_text, rangeFrom(begin));
}

ExpressionTokens::Result ExpressionTokens::readNumber()
{
    auto const begin = _position;
    auto const prefix = std::ranges::find_if(
        Bases, [this](std::string_view text) { return rest().starts_with(text); }, &BaseRow::prefix);
    if (prefix != Bases.end())
    {
        _position += prefix->prefix.size();
        auto const found = readDigits(prefix->base);
        // `0x1.8p3`
        if (rest().starts_with('.') && !rest().starts_with(".."))
        {
            ++_position;
            return failure(ExpressionErrorCode::InvalidNumber,
                           rangeFrom(begin),
                           "only a decimal number may have a fraction");
        }
        return readInteger(begin, found, prefix->base);
    }

    auto whole = readDigits(10);
    if (whole.size() > 1 && whole.front() == '0')
        return failure(ExpressionErrorCode::InvalidNumber,
                       rangeFrom(begin),
                       "leave the leading `0` out, or write `0o` before an octal number");
    // Two are Rust's `1..3`.
    auto const isDecimalPoint = rest().starts_with('.') && !rest().starts_with("..");
    if (isDecimalPoint && !isAt(_text, _position + 1, isDigit))
    {
        ++_position;
        return failure(ExpressionErrorCode::InvalidNumber, rangeFrom(begin), "write a digit behind the `.`");
    }
    if (isDecimalPoint)
    {
        ++_position;
        whole.append(".").append(readDigits(10));
    }
    auto const isExponent = [this] {
        auto const isSign = [](char character) {
            return character == '+' || character == '-';
        };
        auto const digit = _position + (isAt(_text, _position + 1, isSign) ? 2 : 1);
        return isAt(_text, _position, [](char character) { return lowerCase(character) == 'e'; })
               && isAt(_text, digit, isDigit);
    }();
    if (isExponent)
    {
        whole.append(_text.substr(_position, 2));
        _position += 2;
        whole.append(readDigits(10));
    }
    return isDecimalPoint || isExponent ? readReal(begin, whole) : readInteger(begin, whole, 10);
}

ExpressionTokens::Result ExpressionTokens::readInteger(std::size_t begin, std::string const& digits, int base)
{
    auto const ending = readSuffix();
    auto const range = rangeFrom(begin);
    if (digits.empty())
        return failure(ExpressionErrorCode::InvalidNumber, range, "digits are missing behind the prefix");
    auto const row = suffixRowOf(ending);
    if (std::ranges::contains(RealSuffixes, ending, &RealSuffixRow::text) && !ending.empty() && base == 10)
        return failure(
            ExpressionErrorCode::InvalidNumber, range, std::format("write `{}.0{}`", digits, ending));
    if (!ending.empty() && isSeparator(ending.front()))
        return failure(
            ExpressionErrorCode::InvalidNumber,
            range,
            std::format("{} separates two digits and nothing else", inBackquotes(ending.substr(0, 1))));
    if (!row)
        return failure(ExpressionErrorCode::InvalidNumber,
                       range,
                       std::format("{} cannot stand behind these digits", inBackquotes(ending)));

    auto const bits = numberOf(digits, base);
    if (!bits.has_value())
        return failure(ExpressionErrorCode::NumberTooLarge, range, "integers have 64 bits");
    if (*bits > row->largest)
        return failure(ExpressionErrorCode::NumberTooLarge,
                       range,
                       std::format("{} holds none above {}", inBackquotes(ending), row->largest));

    auto result = tokenFrom(TokenKind::Literal, begin);
    result.value = IntegerNode { .bits = *bits,
                                 .type = typeOf(*bits, base, *row, &IntegerTypeRow::type),
                                 .wideType = typeOf(*bits, base, *row, &IntegerTypeRow::wideType),
                                 .suffix = row->suffix };
    result.size = ending.empty() && *bits > LargestSigned ? IntegerSize::BeyondSigned : IntegerSize::Usual;
    return result;
}

ExpressionTokens::Result ExpressionTokens::readReal(std::size_t begin, std::string const& digits)
{
    auto const ending = readSuffix();
    auto const range = rangeFrom(begin);
    auto const row = std::ranges::find(RealSuffixes, ending, &RealSuffixRow::text);
    if (row == RealSuffixes.end())
        return failure(ExpressionErrorCode::InvalidNumber,
                       range,
                       std::format("{} cannot stand behind these digits", inBackquotes(ending)));
    // JSON writes these numbers alike, and its reader rounds the same on every platform.
    auto const number = json::read(digits);
    auto value = number.has_value() ? number->asReal() : std::nullopt;
    if (value.has_value() && row->precision == RealPrecision::Single)
    {
        auto const nearest = nearestFloat(*value);
        value = std::isinf(nearest) ? std::nullopt : std::optional { double { nearest } };
    }
    if (!value.has_value())
        return failure(ExpressionErrorCode::NumberTooLarge, range);
    auto result = tokenFrom(TokenKind::Literal, begin);
    result.value = RealNode { .value = *value, .precision = row->precision };
    return result;
}

std::expected<char32_t, ExpressionError> ExpressionTokens::readCodePoint(std::size_t begin)
{
    constexpr auto LongestCodePoint = std::size_t { 6 };
    constexpr auto Hint = std::string_view { "write `\\u{41}`, with 1 to 6 hexadecimal digits" };
    if (!rest().starts_with('{'))
        return failure(ExpressionErrorCode::InvalidEscape, rangeFrom(begin), std::string { Hint });
    ++_position;
    auto const first = _position;
    while (isAt(_text, _position, [](char character) { return isDigitOf(character, 16); }))
        ++_position;
    auto const digits = partOf(_text, rangeFrom(first));
    if (digits.empty() || digits.size() > LongestCodePoint || !rest().starts_with('}'))
        return failure(ExpressionErrorCode::InvalidEscape, rangeFrom(begin), std::string { Hint });
    ++_position;
    auto const number = numberOf(digits, 16).value_or(0);
    if (number > 0x10'ffff || (number >= 0xd800 && number <= 0xdfff))
        return failure(ExpressionErrorCode::InvalidEscape, rangeFrom(begin), "Unicode has no such character");
    return static_cast<char32_t>(number);
}

std::expected<char32_t, ExpressionError> ExpressionTokens::readEscape()
{
    auto const begin = _position;
    ++_position;
    if (_position == _text.size())
        return failure(ExpressionErrorCode::UnclosedQuote, rangeFrom(begin));
    auto const letter = _text[_position];
    _position = std::min(_position + lengthOfCharacter(letter), _text.size());
    if (letter == 'u')
        return readCodePoint(begin);
    if (letter == 'x')
    {
        auto const digits = _text.substr(_position, 2);
        auto const isWhole = digits.size() == 2
                             && std::ranges::all_of(digits, [](char digit) { return isDigitOf(digit, 16); });
        if (!isWhole)
            return failure(
                ExpressionErrorCode::InvalidEscape, rangeFrom(begin), "two hexadecimal digits follow `\\x`");
        _position += 2;
        auto const number = numberOf(digits, 16).value_or(0);
        // C takes them all for one character.
        if (isAt(_text, _position, [](char digit) { return isDigitOf(digit, 16); }))
        {
            ++_position;
            return failure(ExpressionErrorCode::InvalidEscape,
                           rangeFrom(begin),
                           std::format("C reads more than two digits, write `\\u{{{:x}}}`", number));
        }
        // C has a byte there, whose sign is the platform's, and Rust refuses it.
        if (number > 0x7f)
            return failure(ExpressionErrorCode::InvalidEscape,
                           rangeFrom(begin),
                           std::format("for a character write `\\u{{{0:x}}}`, for a byte `0x{0:x}`", number));
        return static_cast<char32_t>(number);
    }
    auto const row = std::ranges::find(ShortEscapes, letter, &ShortEscapeRow::letter);
    if (row == ShortEscapes.end())
        return failure(ExpressionErrorCode::InvalidEscape,
                       rangeFrom(begin),
                       inBackquotes(partOf(_text, rangeFrom(begin))));
    // C reads `\012` as one octal number.
    if (letter == '0' && isAt(_text, _position, isDigit))
    {
        ++_position;
        return failure(
            ExpressionErrorCode::InvalidEscape, rangeFrom(begin), "write `\\x` and two hexadecimal digits");
    }
    return row->character;
}

ExpressionTokens::Result ExpressionTokens::readCharacter()
{
    auto const begin = _position;
    ++_position;
    auto value = char32_t { 0 };
    if (rest().starts_with('\\'))
    {
        auto const escaped = readEscape();
        if (!escaped.has_value())
            return std::unexpected { escaped.error() };
        value = *escaped;
    }
    else if (!rest().empty() && !rest().starts_with('\''))
    {
        auto const length = lengthOfCharacter(_text[_position]);
        // Valid UTF-8 makes this a character, so there is always a value.
        value = parseCharacter(std::format("'{}'", _text.substr(_position, length)), 4).value_or(0);
        _position += length;
    }
    auto const isOne = _position > begin + 1 && rest().starts_with('\'');
    if (!isOne)
    {
        auto const close = _text.find('\'', _position);
        if (close == std::string_view::npos)
            return failure(ExpressionErrorCode::UnclosedQuote, rangeFrom(begin));
        _position = close + 1;
        return failure(
            ExpressionErrorCode::InvalidCharacter, rangeFrom(begin), "a string stands in double quotes");
    }
    ++_position;
    auto result = tokenFrom(TokenKind::Literal, begin);
    result.value = IntegerNode { .bits = value, .form = IntegerForm::Character };
    return result;
}

ExpressionTokens::Result ExpressionTokens::readString()
{
    auto const begin = _position;
    ++_position;
    auto value = std::string {};
    while (!rest().empty() && !rest().starts_with('"'))
    {
        if (!rest().starts_with('\\'))
        {
            value.push_back(_text[_position]);
            ++_position;
            continue;
        }
        auto const escaped = readEscape();
        if (!escaped.has_value())
            return std::unexpected { escaped.error() };
        auto const encoded = component::canonical::encodeUtf8(*escaped);
        for (auto const byte: encoded.view())
            value.push_back(static_cast<char>(byte));
    }
    if (rest().empty())
        return failure(ExpressionErrorCode::UnclosedQuote,
                       { .begin = static_cast<uint32_t>(begin), .end = static_cast<uint32_t>(begin + 1) });
    ++_position;
    auto result = tokenFrom(TokenKind::Literal, begin);
    result.value = StringNode { .value = std::move(value) };
    return result;
}

} // namespace isoline::symbols::detail
