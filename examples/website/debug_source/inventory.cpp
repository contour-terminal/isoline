// SPDX-License-Identifier: Apache-2.0
//
// The guest that debug_source.cpp debugs: what a shop has, and what that is worth.

// --8<-- [start:guest]
#include <map>
#include <string>

struct Item
{
    int count;
    double price;
};

using Stock = std::map<std::string, Item>;

static double worthOf(Stock const& stock)
{
    if (stock.empty())
        return 0;
    double worth = 0;
    for (auto const& [name, item]: stock)
        worth += item.count * item.price;
    return worth;
}

extern "C" __attribute__((export_name("run"))) int run()
{
    Stock stock { { "apples", { 3, 0.5 } }, { "pears", { 5, 0.25 } } };
    int plums = 4;
    stock["plums"] = Item { plums, 1.5 }; // the breakpoint
    double worth = worthOf(stock);
    return static_cast<int>(worth * 100);
}
// --8<-- [end:guest]
