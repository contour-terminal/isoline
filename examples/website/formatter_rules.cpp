// SPDX-License-Identifier: Apache-2.0
//
// Rules for how a debugger shows values of a program's own types (docs/debug-symbols.md, "Rules for your own
// types"): one of each kind, read as a file of a person who debugs would be, and one that has a mistake in
// it.

#include <array>
#include <cstdlib>
#include <print>
#include <string_view>
#include <utility>

#include <isoline/symbols/FormatterRules.hpp>

namespace symbols = isoline::symbols;

namespace
{

// --8<-- [start:items]
// template <typename T> struct Stack { T* data_; unsigned used_; unsigned room_; };
constexpr auto Items = std::string_view { R"({ "version": 1, "rules": [
  { "type": "app::Stack<*>",
    "variants": [ { "valid": "used_ <= room_",
                    "items": { "data": "data_", "size": "used_" } } ] } ] })" };
// --8<-- [end:items]

// --8<-- [start:list]
// template <typename T> struct Queue { struct Node { Node* next; T value; }; Node* head_; unsigned count_; };
constexpr auto List = std::string_view { R"({ "version": 1, "rules": [
  { "type": "app::Queue<*>",
    "variants": [ { "list": { "first": "head_", "next": "next", "node": "app::Queue<$1>::Node",
                              "value": "value", "size": "count_" } } ] } ] })" };
// --8<-- [end:list]

// --8<-- [start:tree]
// template <typename K, typename V> struct Index
// { struct Node { Node* less; Node* more; std::pair<K, V> entry; }; Node* top_; };
constexpr auto Tree = std::string_view { R"({ "version": 1, "rules": [
  { "type": "app::Index<*, *>",
    "variants": [ { "tree": { "root": "top_", "left": "less", "right": "more", "node": "app::Index<$1, $2>::Node",
                              "value": "entry", "key": "first", "mapped": "second" } } ] } ] })" };
// --8<-- [end:tree]

// --8<-- [start:segments]
// template <typename T> struct Log { T** blocks_; unsigned start_; unsigned size_; }; // Blocks of 4096
// bytes.
constexpr auto Segments = std::string_view { R"({ "version": 1, "rules": [
  { "type": "app::Log<*>",
    "variants": [ { "segments": { "blocks": "blocks_", "start": "start_", "size": "size_",
                                  "blockBytes": 4096, "blockLeast": 1 } } ] } ] })" };
// --8<-- [end:segments]

// --8<-- [start:fields]
// struct Span { int begin_; int end_; void* cache_; };
constexpr auto Fields = std::string_view { R"({ "version": 1, "rules": [
  { "type": "app::Span",
    "variants": [ { "summary": "{begin_} to {end_}",
                    "fields": { "members": [ { "name": "begin", "path": "begin_" },
                                             { "name": "end", "path": "end_" } ] } } ] } ] })" };
// --8<-- [end:fields]

// --8<-- [start:choice]
// template <typename T> struct Maybe { bool has_; union { char none_; T value_; }; };
constexpr auto Choice = std::string_view { R"({ "version": 1, "rules": [
  { "type": "app::Maybe<*>",
    "variants": [ { "when": "has_ == 0", "choice": { "text": "nothing" } },
                  { "choice": { "value": "value_" } } ] } ] })" };
// --8<-- [end:choice]

// --8<-- [start:adapter]
// template <typename T> struct Locked { T value_; int lock_; };
constexpr auto Adapter = std::string_view { R"({ "version": 1, "rules": [
  { "type": "app::Locked<*>",
    "variants": [ { "adapter": { "member": "value_" } } ] } ] })" };
// --8<-- [end:adapter]

} // namespace

int main()
{
    using Row = std::pair<std::string_view, std::string_view>;
    for (auto const& [kind, text]: std::array<Row, 7> { {
             { "items", Items },
             { "list", List },
             { "tree", Tree },
             { "segments", Segments },
             { "fields", Fields },
             { "choice", Choice },
             { "adapter", Adapter },
         } })
    {
        auto const rules = symbols::FormatterRules::read(text);
        if (!rules)
        {
            std::println(stderr, "{}: {}", kind, rules.error().message);
            return EXIT_FAILURE;
        }
        std::println("{}: {} rule", kind, rules->size());
    }

    // --8<-- [start:mistake]
    auto const wrong = symbols::FormatterRules::read(R"({ "version": 1, "rules": [
  { "type": "app::Stack<*>",
    "variants": [ { "items": { "data": "data_", "length": "used_" } } ] } ] })");
    if (!wrong)
        std::println(
            "line {}, column {}: {}", wrong.error().line, wrong.error().column, wrong.error().message);
    // --8<-- [end:mistake]
    return wrong ? EXIT_FAILURE : EXIT_SUCCESS;
}
