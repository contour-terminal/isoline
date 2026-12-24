// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/filesystem/ErrorMapping.hpp>

#include <array>
#include <ranges>
#include <string>
#include <type_traits>

namespace isoline::wasi::filesystem
{

namespace
{
    /// The ErrorCode of case @p Index, with @p detail as `other`'s payload.
    template <std::size_t Index>
    [[nodiscard]] ErrorCode makeCase(std::optional<std::string_view> detail)
    {
        using Case = std::variant_alternative_t<Index, ErrorCode>;
        if constexpr (std::is_same_v<typename Case::Payload, std::optional<std::string>>)
            return ErrorCode { std::in_place_index<Index>,
                               Case { .value = detail.transform(
                                          [](std::string_view text) { return std::string { text }; }) } };
        else
            return ErrorCode { std::in_place_index<Index>, Case {} };
    }

    /// The ErrorCode of case @p index, from a table of every case's maker.
    template <std::size_t... Index>
    [[nodiscard]] ErrorCode caseAt(std::size_t index,
                                   std::optional<std::string_view> detail,
                                   std::index_sequence<Index...> /*cases*/)
    {
        using Maker = ErrorCode (*)(std::optional<std::string_view>);
        static constexpr auto Makers = std::array<Maker, sizeof...(Index)> { &makeCase<Index>... };
        return Makers.at(index)(detail);
    }

    /// The case index of each row, in the rows' order.
    constexpr auto RowCases = [] {
        auto cases = std::array<std::size_t, FsErrorRows.size()> {};
        for (auto const& [index, row]: std::views::zip(std::views::iota(std::size_t { 0 }), FsErrorRows))
            cases.at(index) = caseIndexOf(row.to);
        return cases;
    }();
} // namespace

ErrorCode fsErrorOf(core::fs::FsErrorCode code)
{
    auto const index = static_cast<std::size_t>(code);
    if (index >= FsErrorRows.size())
        return makeCase<caseIndexOf("io")>(std::nullopt);
    return caseAt(RowCases.at(index),
                  FsErrorRows.at(index).detail,
                  std::make_index_sequence<std::variant_size_v<ErrorCode>> {});
}

} // namespace isoline::wasi::filesystem
