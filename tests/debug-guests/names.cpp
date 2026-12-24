// SPDX-License-Identifier: Apache-2.0
//
// A debug guest (guests.txt) of two sources, this and names-other.cpp: what a name means. Nearly every name
// is that of a global, too, which is never the one meant where the guest stops. LiveNames_test.cpp says what
// is.
#include "names.hpp"

int volatile sink = 0;
int volatile one = 1;

int count = 100;
int part = 101;
int hidden = 102;
int step = 103;
int limit = 105;
int shared = 106;
int v = 107;
int only = 108;
int elsewhere = 109;
int total = 110;
int deep = 111;
int own = 112;
int plain = 113;
int picked = 114;
int value = 115;
int room = 116;
int inHeader = 117;

enum Size
{
    Small = 1,
    Large = 2,
};

namespace a
{
int step = 200;
int brought = 201;

namespace inner
{
    int brought = 202;
    int far = 203;
} // namespace inner

enum class Mode
{
    Off,
    On = 4,
};
} // namespace a

/// What the methods below see of their object. The bases have what a type has first.
struct Base
{
    static int shared;
    enum BaseSize
    {
        Large = 50,
    };
    int v = 2;
    int plain = 3;
};

int Base::shared = 300;

struct Derived: Base
{
    union {
        int v;
        float asFloat;
    };
    int count = 3;
    int part = 1;

    [[gnu::noinline]] Derived(): v { 9 } {}

    [[gnu::noinline]] static int ofBases(int argument)
    {
        sink = argument + shared + Large;
        return argument; // stop: static-method
    }

    [[gnu::noinline]] int ofUnion(int argument)
    {
        sink = argument + v + plain;
        keep(this);
        return argument; // stop: method
    }

    /// Captures the object and one of the variables around, and the constant is not captured.
    [[gnu::noinline]] int inLambda(int argument)
    {
        int const limit = 8;
        int own = argument + 1;
        int lost = argument + 2;
        keep(&lost);
        auto const add = [this, own](int more) __attribute__((noinline)) {
            sink = count + part + own + more + limit;
            return more; // stop: lambda
        };
        keep(&add);
        return add(argument) + lost;
    }

    /// Captures everything by reference; a lambda in a lambda.
    [[gnu::noinline]] int inNested(int argument)
    {
        int own = argument + 1;
        auto const outer = [&](int more) __attribute__((noinline)) {
            auto const inner = [&](int most) __attribute__((noinline)) {
                sink = count + own + most;
                return most; // stop: nested-lambda
            };
            keep(&inner);
            return inner(more);
        };
        keep(&outer);
        return outer(argument);
    }
};

[[gnu::noinline]] int withUsing(int argument)
{
    using a::step;
    sink = step + argument;
    return argument; // stop: using-declaration
}

[[gnu::noinline]] int withDirective(int argument)
{
    using namespace a::inner;
    sink = far + argument;
    return argument; // stop: using-directive
}

[[gnu::noinline]] int withAlias(int argument)
{
    namespace short_ = a::inner;
    sink = short_::far + argument;
    return argument; // stop: alias
}

[[gnu::noinline]] int inBlocks(int argument)
{
    if (argument > 100)
    {
        enum
        {
            Small = 71,
        };
        sink = Small + argument;
    }
    int only = argument + 1;
    keep(&only);
    {
        enum
        {
            only = 3,
        };
        sink = only + argument;
        sink = sink + Small; // stop: block
    }
    return only;
}

[[gnu::noinline]] int withUnion(int argument)
{
    union {
        int hidden;
        float asFloat;
    };
    hidden = argument + 32;
    keep(&hidden);
    sink = hidden;
    return argument; // stop: local-union
}

/// A method of a type in a function, whose variables it cannot use, but its constants and statics.
[[gnu::noinline]] int inLocalType(int argument)
{
    static int picked = 21;
    struct Local
    {
        int count = 22;

        [[gnu::noinline]] int method(int more)
        {
            sink = count + picked + more;
            return more; // stop: local-type
        }
    };
    auto local = Local {};
    keep(&local);
    return local.method(argument) + picked;
}

/// Only the second `using` counts in the last block, and none before it.
[[gnu::noinline]] int usingInBlocks(int argument)
{
    if (argument > 100)
    {
        using a::step;
        sink = step - argument;
    }
    sink = step + argument; // stop: closed-using
    {
        using a::step;
        sink = step * argument;
        sink = sink + 1; // stop: open-using
    }
    return argument;
}

[[gnu::always_inline]] inline int inlinedOne(int value)
{
    enum
    {
        Small = 72,
    };
    using a::step;
    int count = value + 40;
    keep(&count);
    sink = count + Small + part + step;
    sink = sink + 1; // stop: inlined
    return count;
}

/// Its name is that of a variable around, which its namespace hides by a function.
namespace hides
{

[[gnu::noinline]] int part(int value)
{
    return value + sink;
}

[[gnu::noinline]] int user(int argument)
{
    sink = part(argument);
    return argument; // stop: function-hides
}

} // namespace hides

/// What stands behind a function is not what it means.
namespace later
{

[[gnu::noinline]] int before(int argument)
{
    sink = only + argument;
    return argument; // stop: declared-behind
}

int only = 5;

} // namespace later

/// On its own line a variable has no value yet, and the outer one of its name is not meant any more.
[[gnu::noinline]] int declares(int argument)
{
    int level = argument + 39;
    keep(&level);
    {
        int level = argument + 40; // stop: declaration
        keep(&level);
        sink = level;
    }
    return level;
}

namespace split
{

[[gnu::noinline]] int inOne(int argument)
{
    sink = elsewhere + argument + Counted::total + onlyElsewhere + inHeader;
    return argument; // stop: other-source
}

struct Outer
{
    static int deep;
    enum
    {
        Medium = 31,
    };

    struct Inner
    {
        [[gnu::noinline]] static int method(int argument)
        {
            sink = deep + argument + Medium;
            return argument; // stop: nested-type
        }
    };
};

int Outer::deep = 32;

} // namespace split

/// What a template was instantiated with is nearer than what is around it.
template <int value>
[[gnu::noinline]] int ofValue(int argument)
{
    sink = value + argument;
    return argument; // stop: function-template
}

template <typename T, int room>
struct Buffer
{
    T kept = 5;

    [[gnu::noinline]] int method(int argument)
    {
        sink = kept + room + argument;
        return argument; // stop: class-template
    }

    template <int value>
    [[gnu::noinline]] int inner(int argument)
    {
        sink = kept + room + value + argument;
        return argument; // stop: member-template
    }
};

namespace withdirective
{

using namespace a;

[[gnu::noinline]] int function(int argument)
{
    sink = brought + argument + static_cast<int>(Mode::On);
    return argument; // stop: directive-around
}

} // namespace withdirective

/// The linker would drop what nobody reads.
[[gnu::used]] int const* const globals[] = {
    &count, &part, &hidden, &step,   &limit,       &shared, &v,    &only,     &elsewhere,        &total,
    &deep,  &own,  &plain,  &picked, &later::only, &value,  &room, &inHeader, &a::inner::brought
};

/// returns: 188
extern "C" __attribute__((export_name("run"))) int run()
{
    auto derived = Derived {};
    keep(&derived);
    int volatile sum = Derived::ofBases(one) + derived.ofUnion(one);
    sum = sum + derived.inLambda(one) + derived.inNested(one);
    sum = sum + withUsing(one) + withDirective(one) + withAlias(one);
    sum = sum + inBlocks(one) + withUnion(one) + inLocalType(one) + declares(one);
    sum = sum + split::inOne(one) + split::Outer::Inner::method(one);
    sum = sum + withdirective::function(one) + usingInBlocks(one) + inlinedOne(one);
    auto buffer = Buffer<int, 9> {};
    sum = sum + ofValue<8>(one) + buffer.method(one) + buffer.inner<10>(one);
    sum = sum + hides::user(one) + later::before(one) + useOwnOfOther();
    return sum;
}
