// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstddef>
#include <deque>
#include <span>
#include <utility>
#include <vector>

namespace isoline::runtime
{

/// A sequence whose elements never move: an element appended stays at its address until it is truncated
/// away, so a reference to it outlives later appends, as a store's instances need (an instance holds
/// references into the others).
///
/// The elements live in a std::deque, which keeps them in place; beside it, a vector of their addresses
/// answers size() and the index operator. A call or a memory access looks an instance up by its address on
/// every step, where the deque's own size() and operator[] are a dozen instructions each (its block
/// arithmetic), the vector's one load.
template <typename T>
class StableVector
{
  public:
    StableVector() = default;
    // A copy's addresses would name the original's elements. A move takes the deque's blocks, which keeps
    // every element, and so every recorded address, where it is. Their exception specifications are the
    // deque's: libstdc++'s move constructor allocates the map it leaves the moved-from deque, so it may
    // throw.
    StableVector(StableVector const&) = delete;
    StableVector& operator=(StableVector const&) = delete;
    StableVector(StableVector&&) = default;
    StableVector& operator=(StableVector&&) = default;
    ~StableVector() = default;

    /// The number of elements.
    [[nodiscard]] std::size_t size() const noexcept { return _addresses.size(); }

    /// The elements it holds room for in its address vector: appends up to it reallocate nothing.
    [[nodiscard]] std::size_t capacity() const noexcept { return _addresses.capacity(); }

    /// Whether it holds no element.
    [[nodiscard]] bool empty() const noexcept { return _addresses.empty(); }

    /// The element at @p index. Precondition: @p index < size().
    [[nodiscard]] T& operator[](std::size_t index) noexcept { return *_addresses[index]; }

    /// The element at @p index. Precondition: @p index < size().
    [[nodiscard]] T const& operator[](std::size_t index) const noexcept { return *_addresses[index]; }

    /// The address of every element, by index: what a reader that keeps no StableVector reference looks an
    /// element up through. Valid until the next append, which may reallocate it (never the elements).
    [[nodiscard]] std::span<T* const> addresses() const noexcept { return _addresses; }

    /// Appends @p element at index size(); no element before it moves. Amortized O(1): the address vector
    /// grows geometrically, from MinimumCapacity on.
    /// @return The appended element.
    T& append(T element)
    {
        // Reserved first: once the element is in place, recording its address cannot fail. Doubled, never
        // grown by one: reserve() allocates exactly what it is asked for, so asking for one more on every
        // append copies every address on every append (10^5 appends took 3.9 s).
        if (_addresses.size() == _addresses.capacity())
            _addresses.reserve(std::max(MinimumCapacity, 2 * _addresses.capacity()));
        _addresses.push_back(&_elements.emplace_back(std::move(element)));
        return *_addresses.back();
    }

    /// Removes every element from index @p count on; the ones before it stay where they are.
    /// Precondition: @p count <= size().
    void truncate(std::size_t count)
    {
        _elements.erase(_elements.begin() + static_cast<std::ptrdiff_t>(count), _elements.end());
        _addresses.resize(count);
    }

    /// The first element, for iteration in index order.
    [[nodiscard]] auto begin() noexcept { return _elements.begin(); }
    /// Past the last element.
    [[nodiscard]] auto end() noexcept { return _elements.end(); }
    /// The first element, for iteration in index order.
    [[nodiscard]] auto begin() const noexcept { return _elements.begin(); }
    /// Past the last element.
    [[nodiscard]] auto end() const noexcept { return _elements.end(); }

  private:
    /// The address vector's first capacity.
    static constexpr auto MinimumCapacity = std::size_t { 16 };

    std::deque<T> _elements;
    std::vector<T*> _addresses;
};

} // namespace isoline::runtime
