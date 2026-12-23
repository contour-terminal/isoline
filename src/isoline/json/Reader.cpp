// SPDX-License-Identifier: Apache-2.0
#include <isoline/json/Reader.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <isoline/json/Limits.hpp>
#include <isoline/json/Position.hpp>
#include <isoline/json/ReadError.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/json/detail/Characters.hpp>
#include <isoline/json/detail/RealNumber.hpp>

namespace isoline::json
{

namespace detail
{
    /// Reads one JSON text, from left to right and without recursion.
    class Reader
    {
      public:
        /// Builds a reader of @p text within @p limits.
        Reader(std::string_view text, Limits const& limits) noexcept: _text { text }, _limits { limits } {}

        /// Reads the text.
        /// @return Its value, or the first thing wrong with it.
        [[nodiscard]] std::expected<Value, ReadError> readText()
        {
            if (_text.size() > std::min(_limits.maxBytes, MaxPositionedBytes))
                return std::unexpected { ReadError { .code = ReadErrorCode::TooLarge } };
            auto next = Next::Value;
            while (next != Next::Nothing)
            {
                skipSpace();
                auto const step = readNext(next);
                if (!step)
                    return std::unexpected { step.error() };
                next = *step;
            }
            skipSpace();
            if (!isAtEnd())
                return refuse(ReadErrorCode::TrailingText);
            return std::move(_result);
        }

      private:
        /// The largest text whose every line and column, that after its end included, a Position holds.
        static constexpr auto MaxPositionedBytes =
            static_cast<std::size_t>(std::numeric_limits<uint32_t>::max() - 1);

        /// What the text may go on with.
        enum class Next : uint8_t
        {
            Nothing,        ///< The value is complete.
            Value,          ///< A value.
            FirstElement,   ///< An array's first element, or its end.
            FirstName,      ///< An object's first name, or its end.
            Name,           ///< An object's name, after a comma.
            CommaOrClosing, ///< What follows a value in an array or object.
        };

        /// An array or object whose end is not read yet.
        struct Open
        {
            Kind kind;         ///< Which of the two.
            std::size_t begin; ///< Its first value in _elements, or its first member in _members.
            Position position; ///< Where it began.
        };

        [[nodiscard]] bool isAtEnd() const noexcept { return _position == _text.size(); }

        /// Whether the next character is @p character.
        [[nodiscard]] bool isAt(char character) const noexcept
        {
            return !isAtEnd() && _text[_position] == character;
        }

        /// Whether the next character is a digit.
        [[nodiscard]] bool isAtDigit() const noexcept
        {
            return !isAtEnd() && _text[_position] >= '0' && _text[_position] <= '9';
        }

        /// The place of the character at @p offset, one in the line that is being read.
        [[nodiscard]] Position positionOf(std::size_t offset) const noexcept
        {
            return { .line = _line, .column = static_cast<uint32_t>(offset - _lineBegin + 1) };
        }

        /// The place of the next character.
        [[nodiscard]] Position here() const noexcept { return positionOf(_position); }

        /// @p code at @p position.
        [[nodiscard]] static std::unexpected<ReadError> refuseAt(Position position,
                                                                 ReadErrorCode code) noexcept
        {
            return std::unexpected { ReadError {
                .line = position.line, .column = position.column, .code = code } };
        }

        /// @p code at the next character, or UnexpectedEnd where there is none.
        [[nodiscard]] std::unexpected<ReadError> refuse(ReadErrorCode code) const noexcept
        {
            return refuseAt(here(), isAtEnd() ? ReadErrorCode::UnexpectedEnd : code);
        }

        /// Skips what may stand between two tokens. Nowhere else does a text hold a line break, so the lines
        /// are counted here.
        void skipSpace() noexcept
        {
            while (isAt(' ') || isAt('\n') || isAt('\r') || isAt('\t'))
                if (_text[_position++] == '\n')
                {
                    ++_line;
                    _lineBegin = _position;
                }
        }

        /// Reads what @p next says.
        /// @return What may follow it.
        [[nodiscard]] std::expected<Next, ReadError> readNext(Next next)
        {
            switch (next)
            {
                case Next::FirstElement:
                    if (isAt(']'))
                        return close();
                    return readValue();
                case Next::FirstName:
                    if (isAt('}'))
                        return close();
                    return readName();
                case Next::Name: return readName();
                case Next::CommaOrClosing: return readCommaOrClosing();
                case Next::Value:
                case Next::Nothing: break;
            }
            return readValue();
        }

        [[nodiscard]] std::expected<Next, ReadError> readCommaOrClosing()
        {
            auto const isObject = _open.back().kind == Kind::Object;
            if (isAt(isObject ? '}' : ']'))
                return close();
            if (!isAt(','))
                return refuse(ReadErrorCode::UnexpectedCharacter);
            ++_position;
            return isObject ? Next::Name : Next::Value;
        }

        /// Reads a member's name and the colon after it.
        [[nodiscard]] std::expected<Next, ReadError> readName()
        {
            if (!isAt('"'))
                return refuse(ReadErrorCode::UnexpectedCharacter);
            auto const position = here();
            auto name = readString();
            if (!name)
                return std::unexpected { name.error() };
            _members.emplace_back(*std::move(name), Value {}, position);
            skipSpace();
            if (!isAt(':'))
                return refuse(ReadErrorCode::UnexpectedCharacter);
            ++_position;
            return Next::Value;
        }

        /// Reads a value, or the start of an array or object.
        [[nodiscard]] std::expected<Next, ReadError> readValue()
        {
            if (isAtEnd())
                return refuse(ReadErrorCode::UnexpectedEnd);
            if (_valueCount == _limits.maxValues)
                return refuse(ReadErrorCode::TooManyValues);
            ++_valueCount;
            auto const position = here();
            switch (_text[_position])
            {
                case '{': return open(Kind::Object, _members.size(), Next::FirstName);
                case '[': return open(Kind::Array, _elements.size(), Next::FirstElement);
                case '"': {
                    auto text = readString();
                    if (!text)
                        return std::unexpected { text.error() };
                    return complete(Value(*std::move(text)), position);
                }
                case 't': return readLiteral("true", true);
                case 'f': return readLiteral("false", false);
                case 'n': return readLiteral("null", nullptr);
                default: return readNumber();
            }
        }

        /// Reads the start of an array or object.
        [[nodiscard]] std::expected<Next, ReadError> open(Kind kind, std::size_t begin, Next next)
        {
            if (_open.size() == _limits.maxDepth)
                return refuse(ReadErrorCode::TooDeep);
            _open.push_back({ .kind = kind, .begin = begin, .position = here() });
            ++_position;
            return next;
        }

        /// Reads the end of the innermost array or object.
        [[nodiscard]] std::expected<Next, ReadError> close()
        {
            auto const [kind, begin, position] = _open.back();
            if (kind == Kind::Object)
                if (auto const repeated = repeatedName(begin))
                    return refuseAt(*repeated, ReadErrorCode::DuplicateName);
            ++_position;
            _open.pop_back();
            if (kind == Kind::Array)
                return complete(Value(takeFrom(_elements, begin)), position);
            auto object = Object {};
            object._members = takeFrom(_members, begin);
            return complete(Value(std::move(object)), position);
        }

        /// Takes the items from @p begin on out of @p items, into a vector of exactly their number.
        template <typename Item>
        [[nodiscard]] static std::vector<Item> takeFrom(std::vector<Item>& items, std::size_t begin)
        {
            auto const first = items.begin() + static_cast<std::ptrdiff_t>(begin);
            auto taken =
                std::vector<Item>(std::make_move_iterator(first), std::make_move_iterator(items.end()));
            items.erase(first, items.end());
            return taken;
        }

        /// Puts a value that began at @p position where it belongs: into the innermost array or object, or as
        /// the text's.
        [[nodiscard]] Next complete(Value&& value, Position position)
        {
            value._position = position;
            if (_open.empty())
            {
                _result = std::move(value);
                return Next::Nothing;
            }
            if (_open.back().kind == Kind::Object)
                _members.back().value = std::move(value);
            else
                _elements.push_back(std::move(value));
            return Next::CommaOrClosing;
        }

        /// Looks for a name used twice among the members from @p begin on.
        /// @return Where the first such name is written for the second time; nothing where all differ.
        [[nodiscard]] std::optional<Position> repeatedName(std::size_t begin)
        {
            /// The most names compared each with each; more are sorted, so that no text costs quadratic time.
            constexpr auto MaxComparedEach = std::size_t { 8 };
            auto const count = _members.size() - begin;
            auto const nameAt = [this](std::size_t index) -> std::string const& {
                return _members[index].name;
            };
            if (count <= MaxComparedEach)
            {
                for (auto const index: std::views::iota(begin, _members.size()))
                    for (auto const earlier: std::views::iota(begin, index))
                        if (nameAt(earlier) == nameAt(index))
                            return _members[index].namePosition;
                return std::nullopt;
            }
            auto order = std::vector<std::size_t> {};
            order.reserve(count);
            for (auto const index: std::views::iota(begin, _members.size()))
                order.push_back(index);
            std::ranges::sort(order, [&nameAt](std::size_t left, std::size_t right) {
                auto const compared = nameAt(left).compare(nameAt(right));
                return compared != 0 ? compared < 0 : left < right;
            });
            auto first = _members.size();
            for (auto const place: std::views::iota(std::size_t { 1 }, count))
                if (order[place] < first && nameAt(order[place - 1]) == nameAt(order[place]))
                    first = order[place];
            return first < _members.size() ? std::optional { _members[first].namePosition } : std::nullopt;
        }

        /// Reads @p literal, which stands for @p value.
        [[nodiscard]] std::expected<Next, ReadError> readLiteral(std::string_view literal, Value value)
        {
            auto const position = here();
            for (auto const character: literal)
            {
                if (!isAt(character))
                    return refuse(ReadErrorCode::UnexpectedCharacter);
                ++_position;
            }
            return complete(std::move(value), position);
        }

        /// Reads one digit or more.
        [[nodiscard]] std::expected<void, ReadError> readDigits()
        {
            if (!isAtDigit())
                return refuse(ReadErrorCode::InvalidNumber);
            while (isAtDigit())
                ++_position;
            return {};
        }

        [[nodiscard]] std::expected<Next, ReadError> readNumber()
        {
            auto const begin = _position;
            auto const position = here();
            if (isAt('-'))
                ++_position;
            else if (!isAtDigit())
                return refuse(ReadErrorCode::UnexpectedCharacter);
            auto const hasLeadingZero = isAt('0');
            auto const integralBegin = _position;
            if (auto const digits = readDigits(); !digits)
                return std::unexpected { digits.error() };
            if (hasLeadingZero && _position - integralBegin > 1)
                return refuseAt(positionOf(integralBegin + 1), ReadErrorCode::InvalidNumber);
            auto isInteger = true;
            if (isAt('.'))
            {
                isInteger = false;
                ++_position;
                if (auto const digits = readDigits(); !digits)
                    return std::unexpected { digits.error() };
            }
            if (isAt('e') || isAt('E'))
            {
                isInteger = false;
                ++_position;
                if (isAt('+') || isAt('-'))
                    ++_position;
                if (auto const digits = readDigits(); !digits)
                    return std::unexpected { digits.error() };
            }
            auto const number = _text.substr(begin, _position - begin);
            if (isInteger)
            {
                if (auto const integer = integerOf<int64_t>(number))
                    return complete(Value(*integer), position);
                if (auto const integer = integerOf<uint64_t>(number))
                    return complete(Value(*integer), position);
            }
            auto const nearest = nearestDouble(number);
            if (!std::isfinite(nearest))
                return refuseAt(position, ReadErrorCode::NumberTooLarge);
            auto value = Value(nearest);
            if (isInteger)
                value._content.emplace<Value::Huge>(nearest);
            return complete(std::move(value), position);
        }

        /// The integer @p number writes; nothing where it does not fit.
        template <typename Integer>
        [[nodiscard]] static std::optional<Integer> integerOf(std::string_view number) noexcept
        {
            auto integer = Integer { 0 };
            auto const read = std::from_chars(number.data(), number.data() + number.size(), integer);
            return read.ec == std::errc {} ? std::optional { integer } : std::nullopt;
        }

        /// Reads a string or a name, from its opening quote on.
        [[nodiscard]] std::expected<std::string, ReadError> readString()
        {
            ++_position;
            auto text = std::string {};
            // The characters from here on that are read and stand for themselves, taken over together.
            auto begin = _position;
            while (true)
            {
                _position = endOfPlainText(_text, _position);
                if (isAtEnd())
                    return refuse(ReadErrorCode::UnexpectedEnd);
                auto const character = _text[_position];
                if (character == '"' || character == '\\')
                {
                    text += _text.substr(begin, _position - begin);
                    if (character == '"')
                    {
                        ++_position;
                        return text;
                    }
                    if (auto const escape = readEscape(text); !escape)
                        return std::unexpected { escape.error() };
                    begin = _position;
                    continue;
                }
                if (static_cast<uint8_t>(character) < 0x20)
                    return refuse(ReadErrorCode::ControlCharacter);
                auto const length = sequenceLength(_text.substr(_position));
                if (length == 0)
                    return refuse(ReadErrorCode::InvalidUtf8);
                _position += length;
            }
        }

        /// Reads an escape, from its backslash on, and appends what it stands for to @p text.
        [[nodiscard]] std::expected<void, ReadError> readEscape(std::string& text)
        {
            auto const begin = _position++;
            if (isAtEnd())
                return refuse(ReadErrorCode::UnexpectedEnd);
            auto const letter = _text[_position];
            if (letter == 'u')
                return readCodePoint(begin).transform(
                    [&text](char32_t codePoint) { append(text, codePoint); });
            if (letter == '/')
                text += '/';
            else if (auto const row = std::ranges::find(ShortEscapes, letter, &ShortEscape::letter);
                     row != ShortEscapes.end())
                text += row->character;
            else
                return refuse(ReadErrorCode::InvalidEscape);
            ++_position;
            return {};
        }

        /// Reads the code point of an escape that starts at @p begin, from its `u` on: one escape, or the two
        /// of a surrogate pair.
        [[nodiscard]] std::expected<char32_t, ReadError> readCodePoint(std::size_t begin)
        {
            auto const loneSurrogate = refuseAt(positionOf(begin), ReadErrorCode::LoneSurrogate);
            auto const first = readCodeUnit();
            if (!first || *first < 0xD800 || *first > 0xDFFF)
                return first;
            if (*first >= 0xDC00 || !_text.substr(_position).starts_with("\\u"))
                return loneSurrogate;
            ++_position;
            auto const second = readCodeUnit();
            if (!second)
                return second;
            if (*second < 0xDC00 || *second > 0xDFFF)
                return loneSurrogate;
            return 0x1'0000 + ((*first - 0xD800) << 10U) + (*second - 0xDC00);
        }

        /// Reads a `u` and the four hexadecimal digits after it.
        [[nodiscard]] std::expected<char32_t, ReadError> readCodeUnit()
        {
            ++_position;
            auto unit = char32_t { 0 };
            for ([[maybe_unused]] auto const digit: std::views::iota(0, 4))
            {
                auto const value = isAtEnd() ? std::nullopt : hexDigit(_text[_position]);
                if (!value)
                    return refuse(ReadErrorCode::InvalidEscape);
                unit = (unit << 4U) | *value;
                ++_position;
            }
            return unit;
        }

        /// The value of a hexadecimal digit; nothing where @p character is none.
        [[nodiscard]] static std::optional<uint8_t> hexDigit(char character) noexcept
        {
            if (character >= '0' && character <= '9')
                return static_cast<uint8_t>(character - '0');
            if (character >= 'a' && character <= 'f')
                return static_cast<uint8_t>(character - 'a' + 10);
            if (character >= 'A' && character <= 'F')
                return static_cast<uint8_t>(character - 'A' + 10);
            return std::nullopt;
        }

        /// Appends @p codePoint, no surrogate, to @p text in UTF-8.
        static void append(std::string& text, char32_t codePoint)
        {
            auto const continuation = [codePoint](uint32_t shift) {
                return static_cast<char>(0b1000'0000U | ((codePoint >> shift) & 0b0011'1111U));
            };
            if (codePoint < 0x80)
            {
                text += static_cast<char>(codePoint);
                return;
            }
            if (codePoint < 0x800)
                text += static_cast<char>(0b1100'0000U | (codePoint >> 6U));
            else
            {
                if (codePoint < 0x1'0000)
                    text += static_cast<char>(0b1110'0000U | (codePoint >> 12U));
                else
                {
                    text += static_cast<char>(0b1111'0000U | (codePoint >> 18U));
                    text += continuation(12);
                }
                text += continuation(6);
            }
            text += continuation(0);
        }

        std::string_view _text;      ///< The text.
        Limits _limits;              ///< What reading it may cost.
        std::size_t _position = 0;   ///< The next character's offset.
        uint32_t _line = 1;          ///< The line it is in.
        std::size_t _lineBegin = 0;  ///< The offset of that line's first character.
        std::size_t _valueCount = 0; ///< How many values were begun.
        std::vector<Open> _open;     ///< The arrays and objects around the next value, the innermost last.
        /// The elements read of every open array, the outermost's first. An array takes its own when it
        /// closes, so each allocates once, for as many as it has.
        std::vector<Value> _elements;
        std::vector<Member> _members; ///< The members read of every open object, likewise.
        Value _result;                ///< The text's value, once complete.
    };
} // namespace detail

std::expected<Value, ReadError> read(std::string_view text, Limits const& limits)
{
    return detail::Reader(text, limits).readText();
}

} // namespace isoline::json
