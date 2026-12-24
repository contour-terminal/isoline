// SPDX-License-Identifier: Apache-2.0
//
// A debug guest (guests.txt): one container of the standard library for each way a formatter goes through
// one, by a pointer and a size, along a list, over a tree, and by members, in a module small enough to be a
// seed of the fuzz targets (docs/fuzzing.md). containers.cpp has all types, and is not. The comments `stop:`,
// `shows:` and `returns:` are read by tests: guests.txt says what they mean.

// The library's functions have no debug information, which would be most of the module; its types have
// theirs.
#pragma clang attribute push(__attribute__((nodebug)), apply_to = hasType(functionType))
#include <list>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <vector>
#pragma clang attribute pop

// Leaves the function with the line of the first value that is not what its comment says.
#define EXPECT(condition)     \
    do                        \
    {                         \
        if (!(condition))     \
            return -__LINE__; \
    } while (0)

// Outside of functions, where they are there at every stop.
// shows: text = "a text too long to lie in the string itself"
std::string text = "a text too long to lie in the string itself";
// shows: row = size 3 { [0] = 1, [1] = 2, [2] = 3 }
std::vector<int> row { 1, 2, 3 };
// shows: names = size 2 { [1] = "a", [2] = "b" }
std::map<int, std::string> names { { 2, "b" }, { 1, "a" } };
// shows: chain = size 3 { [0] = 4, [1] = 5, [2] = 6 }
std::list<int> chain { 4, 5, 6 };
// shows: shared = 7
std::shared_ptr<int> shared { new int { 7 } };

/// returns: 6
extern "C" __attribute__((export_name("run"))) int run()
{
    // shows: mixed = (8, "z")
    std::tuple<int, std::string> mixed { 8, "z" };
    EXPECT(text.size() == 43 && row.back() == 3 && names.size() == 2); // stop: filled
    EXPECT(chain.back() == 6 && *shared == 7 && std::get<0>(mixed) == 8);
    return 6;
}
