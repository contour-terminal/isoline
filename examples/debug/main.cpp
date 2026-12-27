// SPDX-License-Identifier: Apache-2.0
//
// A program to debug with `isoline debug` (README.md). Set a breakpoint in tally(), look at `word` and `counts`,
// and step: `counts` grows by a word at a time.
#include <cstdio>
#include <map>
#include <string>
#include <string_view>

/// Counts the words of a text, which blanks separate.
static std::map<std::string, int> tally(std::string_view text)
{
    auto counts = std::map<std::string, int> {};
    while (!text.empty())
    {
        auto const end = text.find(' ');
        auto const word = text.substr(0, end);
        if (!word.empty())
            ++counts[std::string { word }];
        text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
    }
    return counts;
}

int main(int argc, char** argv)
{
    auto const* const text = argc > 1 ? argv[1] : "one two three two three three";
    for (auto const& [word, count]: tally(text))
        std::printf("%s: %d\n", word.c_str(), count);
    return 0;
}
