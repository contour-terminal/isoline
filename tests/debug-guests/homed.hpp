// SPDX-License-Identifier: Apache-2.0
//
// What both sources of the debug guest `homed` share (guests.txt): classes that clang describes in one source only.
#pragma once

namespace drawn
{

/// Is described where its first virtual function is that is not inline: in homed-other.cpp.
struct Shape
{
    enum Kind
    {
        Flat = 7,
        Solid = 8,
    };

    virtual int area() const;
    int inSecond(int factor) const;

    int sides = 3;
    int weight = 40;
    Kind kind = Solid;
};

/// The same, and what it is made of is described there, too.
struct Round : Shape
{
    int area() const override;
    int around(int factor) const;

    int radius = 5;
};

/// Is described where a constructor is: in homed-other.cpp.
struct Homed
{
    explicit Homed(int first);

    int number;
    int twice;
};

/// Is described in homed.cpp, but not what it is derived from.
struct OfHomed : Homed
{
    OfHomed(): Homed { 11 } {}
    int inDerived(int factor) const;

    int extra = 9;
};

/// One instance of it is made in homed-other.cpp for all.
template <typename T>
struct Crate
{
    T content;
    int filled = 1;
    int sum() const;
};
extern template struct Crate<long>;

} // namespace drawn

namespace std
{
inline namespace __2
{
    /// Three pointers with the names that libc++ has for them, as its headers would describe hundreds of types.
    template <typename T>
    struct Layout
    {
        T* __begin_;
        T* __end_;
        T* __capacity_;
    };

    template <typename T>
    struct vector
    {
        Layout<T> __layout_;
    };
} // namespace __2
} // namespace std

/// What nobody but homed-other.cpp describes.
struct Opaque;

/// The only one there is.
Opaque* opaque();

/// Keeps what an address leads to: the optimiser cannot see that nothing happens to it.
void keep(void const* address);
