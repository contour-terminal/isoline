// SPDX-License-Identifier: Apache-2.0
//
// A debug guest (guests.txt) of two sources, this and homed-other.cpp: objects of classes that this one only
// declares, as clang describes a class once if it can. LiveNames_test.cpp says what the names mean here.
#include "homed.hpp"

int sides = 100;
int weight = 101;
int number = 102;
int extra = 103;
int radius = 104;
int outside = 105;

namespace drawn
{

[[gnu::noinline]] int Shape::inSecond(int factor) const
{
    // shows: factor = 2
    // shows: result = 6
    int const result = sides * factor;
    keep(&result);
    return result; // stop: method
}

[[gnu::noinline]] int Round::around(int factor) const
{
    // shows: factor = 2
    // shows: result = 10
    int const result = radius * factor;
    keep(&result);
    return result; // stop: derived
}

[[gnu::noinline]] int OfHomed::inDerived(int factor) const
{
    // shows: factor = 2
    // shows: result = 22
    int const result = number * factor;
    keep(&result);
    return result; // stop: of-homed
}

} // namespace drawn

/// Returns the line of the first value that differs.
#define EXPECT(condition)     \
    do                        \
    {                         \
        if (!(condition))     \
            return -__LINE__; \
    } while (false)

int objects()
{
    // shows: shape = { sides = 3, weight = 40, kind = Solid }
    drawn::Shape shape;
    // shows: round = { drawn::Shape = { sides = 3, weight = 40, kind = Solid }, radius = 5 }
    drawn::Round round;
    // shows: homed = { number = 21, twice = 42 }
    drawn::Homed homed { 21 };
    // shows: derived = { drawn::Homed = { number = 11, twice = 22 }, extra = 9 }
    drawn::OfHomed derived;
    // shows: several = { [0] = { number = 1, twice = 2 }, [1] = { number = 2, twice = 4 } }
    drawn::Homed several[2] { drawn::Homed { 1 }, drawn::Homed { 2 } };
    // shows: crate = { content = 6, filled = 1 }
    drawn::Crate<long> crate { 6 };
    // shows: list = size 2 { [0] = { number = 1, twice = 2 }, [1] = { number = 2, twice = 4 } }
    std::vector<drawn::Homed> list { { several, several + 2, several + 2 } };
    Opaque* hidden = opaque();

    EXPECT(shape.area() == 120 && shape.inSecond(2) == 6); // stop: objects
    EXPECT(round.area() == 25 && round.around(2) == 10);
    EXPECT(derived.inDerived(2) == 22 && derived.extra == 9);
    EXPECT(homed.twice == 42 && several[1].twice == 4 && crate.sum() == 7);
    EXPECT(list.__layout_.__end_ - list.__layout_.__begin_ == 2 && hidden != nullptr);
    return 0;
}

/// returns: 1
extern "C" __attribute__((export_name("run"))) int run()
{
    int const failed = objects();
    keep(&sides);
    keep(&weight);
    keep(&number);
    keep(&extra);
    keep(&radius);
    keep(&outside);
    return failed != 0 ? failed : 1;
}
