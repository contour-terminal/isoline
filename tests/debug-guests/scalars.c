/* SPDX-License-Identifier: Apache-2.0
 *
 * A debug guest (guests.txt): C's scalar types, arguments, nested blocks, statics and a loop, for a 32-bit
 * and a 64-bit memory. The comments `stop:`, `shows:` and `returns:` are read by tests: guests.txt says what
 * they mean.
 *
 * It must do without a C library and without compiler-rt, as the SDK has neither for wasm64: no 128-bit
 * multiplication or division, and no call of memcpy().
 */
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Leaves the function with the line of the first value that is not what its comment says. */
#define EXPECT(condition)     \
    do                        \
    {                         \
        if (!(condition))     \
            return -__LINE__; \
    } while (0)

enum Level
{
    LevelLow = -1,
    LevelNone = 0,
    LevelHigh = 5
};

typedef uint32_t Handle;

struct Node
{
    int value;
    struct Node* next;
};

// shows: globalCounter = 41
int globalCounter = 41;
// shows: globalAdded = 5
int globalAdded = 5;
// shows: globalWide = 18446744073709551615
static uint64_t globalWide = UINT64_MAX;
// shows: globalText = "wasm"
char const* globalText = "wasm";
// shows: globalTail = { value = 2, next = null }
struct Node globalTail = { 2, NULL };
// shows: globalHead = { value = 1, next = &globalTail }
struct Node globalHead = { 1, &globalTail };
// shows: globalGrid = { [0] = { [0] = 1, [1] = 2, [2] = 3 }, [1] = { [0] = 4, [1] = 5, [2] = 6 } }
int globalGrid[2][3] = { { 1, 2, 3 }, { 4, 5, 6 } };

static int integers(void)
{
    // shows: signedChar = -5 '\xfb'
    signed char signedChar = -5;
    // shows: unsignedChar = 200 '\xc8'
    unsigned char unsignedChar = 200;
    // shows: letter = 65 'A'
    char letter = 'A';
    // shows: newline = 10 '\n'
    char newline = '\n';
    // shows: zero = 0 '\0'
    char zero = 0;
    // shows: shortest = -32768
    short shortest = SHRT_MIN;
    // shows: unsignedShort = 65535
    unsigned short unsignedShort = USHRT_MAX;
    // shows: lowest = -2147483648
    int lowest = INT_MIN;
    // shows: highest = 4294967295
    unsigned int highest = UINT_MAX;
    // shows: lowestWide = -9223372036854775808
    long long lowestWide = LLONG_MIN;
    // shows: highestWide = 18446744073709551615
    unsigned long long highestWide = ULLONG_MAX;
    // shows: size = 4000
    size_t size = 4000;
    // shows: handle = 7
    Handle handle = 7;
    // shows: yes = true
    bool yes = true;
    // shows: no = false
    bool no = false;
    // shows: level = LevelHigh
    enum Level level = LevelHigh;
    // shows: negative = LevelLow
    enum Level negative = LevelLow;
    // shows: unknown = 3
    enum Level unknown = (enum Level) 3;

    EXPECT(signedChar == -5 && unsignedChar == 200); // stop: integers
    EXPECT(letter == 65 && newline == 10 && zero == 0);
    EXPECT(shortest == -32768 && unsignedShort == 65535);
    EXPECT(lowest == -2147483647 - 1 && highest == 4294967295U);
    EXPECT(lowestWide == -9223372036854775807LL - 1 && highestWide == 18446744073709551615ULL);
    EXPECT(size == 4000 && handle == 7);
    EXPECT(yes && !no);
    EXPECT(level == 5 && negative == -1 && (int) unknown == 3);
    return 0;
}

static int floats(void)
{
    // shows: single = 1.5
    float single = 1.5F;
    // shows: inexact = 0.1
    float inexact = 0.1F;
    // shows: twice = -2.25
    double twice = -2.25;
    // shows: large = 1e+100
    double large = 1e100;
    // shows: negativeZero = -0
    double negativeZero = -0.0;
    // shows: infinite = inf
    double infinite = __builtin_inf();

    EXPECT(single * 2 == 3 && inexact == 0.1F); // stop: floats
    EXPECT(twice * 4 == -9 && large == 1e100);
    EXPECT(negativeZero == 0 && __builtin_signbit(negativeZero) && infinite > large);
    return 0;
}

static int pointers(void)
{
    // shows: target = 7
    int target = 7;
    // shows: pointer = &target { * = 7 }
    int* pointer = &target;
    // shows: constant = &globalCounter { * = 41 }
    int const* constant = &globalCounter;
    // shows: indirect = &pointer { * = &target }
    int** indirect = &pointer;
    // shows: untyped = &target
    void* untyped = &target;
    // shows: none = null
    int* none = NULL;
    // shows: text = "a \"b\"\n"
    char const* text = "a \"b\"\n";
    // shows: buffer = { [0] = 97 'a', [1] = 98 'b', [2] = 99 'c', [3] = 0 '\0' }
    char buffer[4] = { 'a', 'b', 'c', 0 };
    // shows: numbers = { [0] = 10, [1] = 20, [2] = 30 }
    int numbers[3] = { 10, 20, 30 };

    EXPECT(*pointer == 7 && *constant == 41 && **indirect == 7); // stop: pointers
    EXPECT(untyped == pointer && none == NULL);
    EXPECT(text[2] == '"' && text[5] == '\n' && text[6] == 0);
    EXPECT(buffer[2] == 'c' && numbers[0] + numbers[1] + numbers[2] == 60);
    return 0;
}

/* Two blocks that each hide a name of the function's. */
static int shadowed(int value)
{
    // shows: value = 1
    // shows: result = 2
    int result = value + 1;
    {
        // shows: value = 20
        int value = 20;
        {
            // shows: value = 300
            int value = 300;
            EXPECT(value == 300); // stop: shadowed-inner
        }
        EXPECT(value == 20); // stop: shadowed-middle
    }
    EXPECT(value == 1); // stop: shadowed-outer
    // shows: late = 9
    int late = 9;
    EXPECT(late == 9 && result == 2); // stop: shadowed-late
    return 0;
}

/* A static of a function: it keeps its value from call to call. */
static int counted(void)
{
    // shows: calls = 11
    static int calls = 10;
    calls += 1;
    return calls; // stop: counted
}

/* The loop's header has code at several addresses. The stop in its body is met three times, with step and sum
 * 1 and 0, 2 and 1, 3 and 3. */
static int summed(int count)
{
    // shows: count = 3
    // shows: sum = 0
    int sum = 0;
    // shows at summed: step = 1
    for (int step = 1; step <= count; ++step) // stop: loop-header
        sum += step;                          // stop: summed
    return sum;
}

/* Three members: too many for one Wasm value, so that a caller passes the address of a copy. */
struct Triple
{
    int first;
    int second;
    int third;
};

/* An argument passed by value whose Wasm local holds its address, and not its value. */
static int sumOf(struct Triple triple, int factor)
{
    // shows: triple = { first = 1, second = 20, third = 300 }
    // shows: factor = 2
    // shows: sum = 321
    int sum = triple.first + triple.second + triple.third;
    return sum * factor; // stop: by-value
}

/* A structure returned by value: the caller passes the address at which it is to lie. */
static struct Triple tripleFrom(int first)
{
    // shows: first = 1
    // shows: made = { first = 1, second = 20, third = 300 }
    struct Triple made = { first, first * 20, first * 300 };
    return made; // stop: returned-by-value
}

static int structures(void)
{
    // shows: returned = { first = 1, second = 20, third = 300 }
    struct Triple returned = tripleFrom(1);

    EXPECT(sumOf(returned, 2) == 642); // stop: structures
    return 0;
}

/* What a debugger may change here: adding N to the local, to the member behind the pointer or to globalAdded
 * makes run() return N more. */
static int changeable(struct Node* node)
{
    // shows: node = &added { * = { value = 4, next = null } }
    // shows: local = 3
    int local = 3;
    return local + node->value + globalAdded; // stop: changeable
}

/* Arguments of every value type of WebAssembly. */
static double mixed(int a, long long b, float c, double d)
{
    // shows: a = 1
    // shows: b = 2
    // shows: c = 3.5
    // shows: d = 4.25
    // shows: total = 10.75
    double total = a + b + c + d;
    return total; // stop: mixed
}

/* Nobody calls it: the linker drops its code, and its debug information stays, with an address that says so.
 */
int dropped(int value)
{
    int never = value * 2;
    return never;
}

/// returns: 77
__attribute__((export_name("run"))) int run(void)
{
    int failure = integers();
    if (failure == 0)
        failure = floats();
    if (failure == 0)
        failure = pointers();
    if (failure == 0)
        failure = shadowed(1);
    if (failure == 0)
        failure = structures();
    if (failure != 0)
        return failure;
    EXPECT(globalWide + 1 == 0 && globalText[3] == 'm');
    EXPECT(globalHead.next->value == 2 && globalTail.next == NULL && globalGrid[1][2] == 6);
    EXPECT(mixed(1, 2, 3.5F, 4.25) == 10.75);
    // shows: added = { value = 4, next = null }
    struct Node added = { 4, NULL };
    // shows: total = 77
    int total = globalCounter + counted() + summed(3) + changeable(&added) + 7;
    return total; // stop: run
}
