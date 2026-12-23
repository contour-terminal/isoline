// SPDX-License-Identifier: Apache-2.0
#include <isoline/json/Writer.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/json/Value.hpp>
#include <isoline/json/detail/Characters.hpp>

namespace isoline::json
{

namespace
{
    /// Writes values one after the other into a text.
    class Writer
    {
      public:
        /// Writes @p value, and all it holds, without recursion.
        void writeAll(Value const& value)
        {
            begin(value);
            while (!_open.empty())
            {
                auto& innermost = _open.back();
                if (innermost.next == innermost.size)
                {
                    _text += innermost.object != nullptr ? '}' : ']';
                    _open.pop_back();
                    continue;
                }
                if (innermost.next != 0)
                    _text += ',';
                auto const index = innermost.next++;
                // begin() may move what `innermost` refers to.
                if (innermost.object != nullptr)
                {
                    auto const& member = innermost.object->begin()[static_cast<std::ptrdiff_t>(index)];
                    writeString(member.name);
                    _text += ':';
                    begin(member.value);
                }
                else
                    begin((*innermost.array)[index]);
            }
        }

        /// Takes the text.
        [[nodiscard]] std::string take() && { return std::move(_text); }

      private:
        /// An array or object whose end is not written yet.
        struct Open
        {
            Array const* array = nullptr;   ///< The array, or null.
            Object const* object = nullptr; ///< The object, or null.
            std::size_t size = 0;           ///< How many values it holds.
            std::size_t next = 0;           ///< Which one is next.
        };

        /// Writes a value that holds no others, or the start of one that does.
        void begin(Value const& value)
        {
            if (auto const text = value.asString())
                writeString(*text);
            else if (auto const* const array = value.asArray())
            {
                _text += '[';
                _open.push_back({ .array = array, .size = array->size() });
            }
            else if (auto const* const object = value.asObject())
            {
                _text += '{';
                _open.push_back({ .object = object, .size = object->size() });
            }
            else if (auto const boolean = value.asBoolean())
                _text += *boolean ? "true" : "false";
            else if (value.isNull())
                _text += "null";
            else if (value.kind() == Kind::Integer)
                writeNumber(*value.asInteger());
            else if (value.kind() == Kind::UnsignedInteger)
                writeNumber(*value.asUnsigned());
            else if (value.kind() == Kind::HugeInteger)
                writeHugeInteger(*value.asReal());
            else
                writeReal(*value.asReal());
        }

        /// Writes a number as short as it reads back.
        /// @return Its text, which lives until the next write.
        template <typename Number>
        std::string_view writeNumber(Number number)
        {
            // Long enough for the shortest text of any double and any int64_t.
            auto digits = std::array<char, 32> {};
            auto const written = std::to_chars(digits.data(), digits.data() + digits.size(), number);
            auto const length = static_cast<std::size_t>(written.ptr - digits.data());
            _text.append(digits.data(), length);
            return std::string_view(_text).substr(_text.size() - length);
        }

        /// Writes the double that stands for an integer beyond int64_t and uint64_t, so that it is read as
        /// one.
        void writeHugeInteger(double number)
        {
            // An integer a little below -2^63 is rounded to it, which int64_t holds: the next one is written.
            if (number == -0x1p63)
            {
                _text += "-9223372036854775809";
                return;
            }
            // Every digit of the largest double, and its sign.
            auto digits = std::array<char, 320> {};
            auto const written =
                std::to_chars(digits.data(), digits.data() + digits.size(), number, std::chars_format::fixed);
            _text.append(digits.data(), static_cast<std::size_t>(written.ptr - digits.data()));
        }

        /// Writes a real number so that it is read as one.
        void writeReal(double number)
        {
            if (!std::isfinite(number))
                _text += "null";
            else if (writeNumber(number).find_first_of(".e") == std::string_view::npos)
                _text += ".0";
        }

        /// Writes a string or a name.
        void writeString(std::string_view text)
        {
            _text += '"';
            auto position = std::size_t { 0 };
            while (position < text.size())
            {
                auto const plainEnd = detail::endOfPlainText(text, position);
                _text += text.substr(position, plainEnd - position);
                position = plainEnd;
                if (position < text.size())
                    position += writeSpecial(text.substr(position));
            }
            _text += '"';
        }

        /// Writes the character @p text starts with, one endOfPlainText() stops at.
        /// @return Its length in @p text.
        std::size_t writeSpecial(std::string_view text)
        {
            auto const byte = static_cast<uint8_t>(text.front());
            if (byte >= 0x80)
            {
                auto const length = detail::sequenceLength(text);
                // U+FFFD, the replacement character, for a byte that is no UTF-8.
                _text += length != 0 ? text.substr(0, length) : std::string_view { "\xEF\xBF\xBD" };
                return std::max(length, std::size_t { 1 });
            }
            auto const escape =
                std::ranges::find(detail::ShortEscapes, text.front(), &detail::ShortEscape::character);
            _text += '\\';
            if (escape != detail::ShortEscapes.end())
                _text += escape->letter;
            else
            {
                constexpr auto HexDigits = std::string_view { "0123456789abcdef" };
                _text += "u00";
                _text += HexDigits[byte >> 4U];
                _text += HexDigits[byte & 0b1111U];
            }
            return 1;
        }

        std::string _text;       ///< What is written.
        std::vector<Open> _open; ///< The arrays and objects around the next value, the innermost last.
    };
} // namespace

std::string write(Value const& value)
{
    auto writer = Writer {};
    writer.writeAll(value);
    return std::move(writer).take();
}

} // namespace isoline::json
