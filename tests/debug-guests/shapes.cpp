// SPDX-License-Identifier: Apache-2.0
//
// A debug guest (guests.txt): C++'s own types, without the standard library's: bases, a virtual base, unions,
// bit fields, enumerations, pointers, references, arrays of arrays, static members, 128-bit integers and
// pointers to functions. The comments `stop:`, `shows:` and `returns:` are read by tests: guests.txt says
// what they mean.
#include <cstdint>

// Leaves the function with the line of the first value that is not what its comment says.
#define EXPECT(condition)     \
    do                        \
    {                         \
        if (!(condition))     \
            return -__LINE__; \
    } while (0)

namespace geometry
{

enum class Color : uint8_t
{
    Red,
    Green,
    Blue = 7
};

/// Bits that combine: a value may be several enumerators at once.
enum Access : unsigned
{
    None = 0,
    Read = 1,
    Write = 2,
    Execute = 4
};

struct Named
{
    int id = 0;
};

struct Colored
{
    Color color = Color::Red;
};

/// Two bases and a static member.
struct Point: Named, Colored
{
    int x = 0;
    double y = 0;
    static int count;
    static constexpr int Dimensions = 2;

    Point(int id, Color color, int x, double y): Named { id }, Colored { color }, x { x }, y { y } {}

    /// A member function: `this` is its first argument.
    [[nodiscard]] int length(int scale) const
    {
        // shows: scale = 3
        // shows: doubled = 20
        int const doubled = x * 2;
        return doubled * scale + id; // stop: member
    }

    /// An overload: a breakpoint on the name takes both.
    [[nodiscard]] int length() const
    {
        return x; // stop: member-overload
    }
};
// shows: count = 2
int Point::count = 2;

/// A function in a namespace that has a name.
int weighted(Point const& point, int weight)
{
    // shows: weight = 4
    // shows: product = 40
    int const product = point.x * weight;
    return product; // stop: namespace-function
}

} // namespace geometry

using geometry::Access;
using geometry::Color;
using geometry::Point;

namespace
{

struct Flags
{
    unsigned low : 3;
    signed middle : 7;
    unsigned across : 30;
    bool set : 1;
    Color color : 4;
    uint64_t wide : 40;
};

union Number {
    uint32_t bits;
    float real;
    uint8_t bytes[4];
};

/// A tagged value with an unnamed union and an unnamed structure in it.
struct Tagged
{
    int tag;
    union {
        int whole;
        struct
        {
            short first;
            short second;
        };
    };
};

struct Animal
{
    int legs = 4;
    virtual ~Animal() = default;
    [[nodiscard]] virtual int noise() const { return legs; }
};

struct Swimmer: virtual Animal
{
    int fins = 2;
};

struct Walker: virtual Animal
{
    int steps = 100;
};

/// One Animal, shared by both bases.
struct Duck: Swimmer, Walker
{
    int feathers = 1000;
    [[nodiscard]] int noise() const override
    {
        return legs + fins + steps + feathers; // stop: virtual
    }
};

using Operation = int (*)(int, int);

int add(int left, int right)
{
    // shows: left = 2
    // shows: right = 3
    return left + right; // stop: callback
}

template <typename T>
T twice(T value)
{
    // shows: value = 4
    // shows: result = 8
    T result = value + value;
    return result; // stop: template
}

/// A static member whose value stands in the debug information alone, as those of std::numeric_limits do.
struct Bounded
{
    int id;
    static constexpr long long Lowest = INT64_MIN;
};

/// Three members: too many for one Wasm value, so that a caller passes the address of a copy.
struct Triple
{
    int first;
    int second;
    int third;
};

/// An argument passed by value whose Wasm local holds its address, and not its value.
int sumOf(Triple triple, int factor)
{
    // shows: triple = { first = 1, second = 20, third = 300 }
    // shows: factor = 2
    // shows: sum = 321
    int const sum = triple.first + triple.second + triple.third;
    return sum * factor; // stop: by-value
}

/// A structure returned by value: the caller passes the address at which it is to lie.
Triple tripleFrom(int first)
{
    // shows: first = 1
    // shows: made = { first = 1, second = 20, third = 300 }
    Triple const made { first, first * 20, first * 300 };
    return made; // stop: returned-by-value
}

/// A constructor with a body, and a function in one line.
struct Built
{
    int first;
    int second = 0;

    explicit Built(int value): first { value }
    {
        // shows: value = 6
        // shows: doubled = 12
        int const doubled = value * 2;
        second = doubled; // stop: constructor
    }

    [[nodiscard]] int total() const { return first + second; } // stop: one-line
};

int calls()
{
    // shows: triple = { first = 1, second = 20, third = 300 }
    Triple triple = tripleFrom(1);
    // shows: built = { first = 6, second = 12 }
    Built built { 6 };

    EXPECT(sumOf(triple, 2) == 642); // stop: calls
    EXPECT(built.total() == 18);
    return 0;
}

int structures()
{
    // shows: point = { geometry::Named = { id = 5 }, geometry::Colored = { color = Blue }, x = 10, y = 2.5,
    // count = 2, Dimensions = 2 }
    Point point { 5, Color::Blue, 10, 2.5 };
    // shows: duck = { Swimmer = { Animal = { legs = 4 }, fins = 2 }, Walker = { Animal = { legs = 4 }, steps
    // = 100 }, feathers = 1000 }
    Duck duck;
    // shows: animal = { legs = 4 }
    Animal const& animal = duck;
    // shows: tagged = { tag = 1, (anonymous union) = { whole = 131073, (anonymous struct) = { first = 1,
    // second = 2 } } }
    Tagged tagged { .tag = 1, .whole = 0x00020001 };
    // shows: number = { bits = 1065353216, real = 1, bytes = { [0] = 0 '\0', [1] = 0 '\0', [2] = 128 '\x80',
    // [3] = 63 '?' } }
    Number number { .real = 1.0F };
    // shows: unnamed = { inside = 3 }
    struct
    {
        int inside;
    } unnamed { 3 };

    EXPECT(point.id == 5 && point.color == Color::Blue); // stop: structures
    EXPECT(point.x == 10 && point.y == 2.5);
    EXPECT(Point::count == 2 && point.length(3) == 65 && point.length() == 10);
    EXPECT(geometry::weighted(point, 4) == 40);
    EXPECT(animal.legs == 4 && animal.noise() == 1106);
    EXPECT(tagged.first == 1 && tagged.second == 2 && tagged.tag == 1);
    EXPECT(number.bits == 1065353216 && number.bytes[2] == 128 && number.bytes[3] == '?');
    EXPECT(unnamed.inside == 3);
    return 0;
}

int fields()
{
    // shows: flags = { low = 5, middle = -9, across = 715827882, set = true, color = Green, wide =
    // 1094624909430 }
    Flags flags {
        .low = 5, .middle = -9, .across = 0x2AAAAAAA, .set = true, .color = Color::Green, .wide = 0xFEDCBA9876
    };
    // shows: color = Green
    Color color = Color::Green;
    // shows: unknown = 9
    Color unknown = static_cast<Color>(9);
    // shows: none = None
    Access none = Access::None;
    // shows: single = Write
    Access single = Access::Write;
    // shows: combined = Read | Execute
    Access combined = static_cast<Access>(Access::Read | Access::Execute);
    // shows: beyond = 10
    Access beyond = static_cast<Access>(Access::Write | 0b1000);

    EXPECT(flags.low == 5 && flags.middle == -9 && flags.across == 715827882); // stop: fields
    EXPECT(flags.set && flags.color == Color::Green && flags.wide == 1094624909430);
    EXPECT(color == Color::Green && static_cast<int>(unknown) == 9);
    EXPECT(none == 0 && single == 2 && combined == 5 && beyond == 10);
    return 0;
}

int indirections()
{
    // shows: point = { geometry::Named = { id = 1 }, geometry::Colored = { color = Red }, x = 4, y = 0.5,
    // count = 2, Dimensions = 2 }
    Point point { 1, Color::Red, 4, 0.5 };
    // shows: pointer = &point
    Point* pointer = &point;
    // shows: reference = { geometry::Named = { id = 1 }, geometry::Colored = { color = Red }, x = 4, y = 0.5,
    // count = 2, Dimensions = 2 }
    Point& reference = point;
    // shows: number = 6
    int number = 6;
    // shows: same = 6
    int const& same = number;
    // shows: temporary = 7
    int&& temporary = number + 1;
    // shows: none = null
    int* none = nullptr;
    // shows: wild = 0xfffffff0
    int* wild = reinterpret_cast<int*>(0xFFFFFFF0);
    // shows: grid = { [0] = { [0] = 1, [1] = 2, [2] = 3 }, [1] = { [0] = 4, [1] = 5, [2] = 6 } }
    int grid[2][3] = { { 1, 2, 3 }, { 4, 5, 6 } };
    // shows: row = { [0] = 4, [1] = 5, [2] = 6 }
    int (&row)[3] = grid[1];
    // shows: operation = &add
    Operation operation = &add;
    // shows: noOperation = null
    Operation noOperation = nullptr;
    int Point::* member = &Point::x;
    int (Point::*method)() const = &Point::length;

    EXPECT(pointer->x == 4 && reference.y == 0.5 && Point::count == 2); // stop: indirections
    EXPECT(same == 6 && temporary == 7 && none == nullptr);
    EXPECT(reinterpret_cast<uintptr_t>(wild) == 0xFFFFFFF0);
    EXPECT(grid[0][2] == 3 && row[2] == 6);
    EXPECT(operation(2, 3) == 5 && noOperation == nullptr);
    EXPECT(point.*member == 4 && (point.*method)() == 4);
    return 0;
}

int wideIntegers()
{
    // shows: negative = -1267650600228229401496703205376
    __int128 negative = -(static_cast<__int128>(1) << 100);
    // shows: largest = 340282366920938463463374607431768211455
    unsigned __int128 largest = ~static_cast<unsigned __int128>(0);
    // shows: narrow = 120 'x'
    char8_t narrow = u8'x';
    // shows: middle = 233 'é'
    char16_t middle = u'\u00e9';
    // shows: wide = 8364 '€'
    char32_t wide = U'\u20ac';
    // shows: bounded = { id = 3, Lowest = -9223372036854775808 }
    Bounded bounded { 3 };

    EXPECT(negative < 0 && (negative >> 100) == -1 && largest + 1 == 0); // stop: wide-integers
    EXPECT(narrow == 120 && middle == 233 && wide == 8364);
    EXPECT(bounded.id == 3 && Bounded::Lowest == INT64_MIN);
    return 0;
}

} // namespace

// shows: globalPoint = { geometry::Named = { id = 9 }, geometry::Colored = { color = Green }, x = 8, y =
// 0.25, count = 2, Dimensions = 2 }
Point globalPoint { 9, Color::Green, 8, 0.25 };
// shows: globalPointer = &globalPoint
Point* globalPointer = &globalPoint;
// shows: globalOperation = &add
Operation globalOperation = &add;

/// A constant without a place in memory. Clang writes its value as an unsigned number.
// shows: lowest = -9223372036854775808
constexpr long long lowest = INT64_MIN;

/// Nobody calls it: the linker drops its code, and its debug information stays.
int dropped(Point const& point)
{
    int const never = point.x * 2;
    return never;
}

/// returns: 42
extern "C" __attribute__((export_name("run"))) int run()
{
    int failure = structures();
    if (failure == 0)
        failure = fields();
    if (failure == 0)
        failure = indirections();
    if (failure == 0)
        failure = wideIntegers();
    if (failure == 0)
        failure = calls();
    if (failure != 0)
        return failure;
    EXPECT(globalPointer->id == 9 && globalPoint.color == Color::Green && globalPoint.x == 8);
    EXPECT(globalOperation(2, 3) == 5);
    EXPECT(twice(4) == 8 && twice(1.5) == 3.0);
    EXPECT(lowest + globalPointer->id == 9 - INT64_MAX - 1);
    // shows: result = 42
    int const result = globalPointer->x * 5 + Point::count;
    return result; // stop: run
}
