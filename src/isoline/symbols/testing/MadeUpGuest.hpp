// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <span>
#include <utility>

#include <isoline/symbols/Target.hpp>

// A guest that was never run, for the fuzz targets and the test of changed guests: what its memory holds is
// made up, but so that the containers of a C++ program have elements in it. It needs no test framework.

namespace isoline::symbols::testing
{

/// What the memory of a MadeUpGuest is like.
enum class MadeUpMemory : uint8_t
{
    /// 1 MiB. The seed chooses how its words hang together: along a chain, around in a ring, over a tree,
    /// over one that leads back into itself, or not at all; and how many of them are another word all the
    /// same, which is an address inside, sometimes its own or one close to it, a small number, or any.
    Varied,
    /// 64 MiB with one chain through all of it, which is too long to be walked to its end.
    LongChain,
};

/// A guest whose memory and locals follow from their address, their number and a seed, but for what was
/// written since.
class MadeUpGuest final: public IGuest
{
  public:
    /// Makes one up.
    /// @param seed Which one: each has another memory. Of 5 behind each other each hangs together in another
    ///             way, and in 8 nodes begin at each multiple of 4 bytes once: every variable is a node of
    ///             every kind in some of 40.
    /// @param memory What its memory is like.
    MadeUpGuest(uint32_t seed, MadeUpMemory memory):
        _seed { mixed(seed, 1) }, _memory { memory }, _phase { (seed % Phases) * WordBytes }
    {
        constexpr auto EveryLinks =
            std::to_array({ Links::None, Links::Chain, Links::Ring, Links::Tree, Links::Knot });
        constexpr auto EveryNoise = std::to_array<uint32_t>({ 0, 1, 4 });
        if (memory == MadeUpMemory::LongChain)
            return;
        _links = EveryLinks[seed % EveryLinks.size()];
        _noise = EveryNoise[(_seed >> 4U) % EveryNoise.size()];
    }

    /// How many times the memory was read, or tried to be.
    [[nodiscard]] uint64_t reads() const noexcept { return _reads; }

    /// Forgets what was written.
    void restore()
    {
        _bytes.clear();
        _values.clear();
    }

    [[nodiscard]] std::expected<void, ReadError> readMemory(uint64_t address,
                                                            std::span<std::byte> into) override
    {
        ++_reads;
        if (!isInside(address, into.size()))
            return std::unexpected { ReadError::OutsideMemory };
        for (auto& byte: into)
        {
            auto const place = static_cast<uint32_t>(address++);
            auto const written = _bytes.find(place);
            auto const inWord = place % WordBytes;
            byte = written != _bytes.end() ? written->second
                                           : static_cast<std::byte>(wordAt(place - inWord) >> (8 * inWord));
        }
        return {};
    }

    [[nodiscard]] std::optional<WasmBits> readWasm(WasmSpace space, uint32_t index) override
    {
        if (space == WasmSpace::Operand || index > 40)
            return std::nullopt;
        if (auto const written = _values.find({ space, index }); written != _values.end())
            return written->second;
        auto bits = WasmBits { .size = static_cast<uint8_t>(index % 3 == 0 ? 8 : 4) };
        // An address, as the frame base is one.
        auto value = 0x1'0000U + (index * 0x40U) + (_seed & 0xffcU);
        for (auto& byte: std::span { bits.bytes }.first<4>())
            byte = static_cast<std::byte>(std::exchange(value, value >> 8U));
        return bits;
    }

    [[nodiscard]] std::expected<void, WriteError> writeMemory(uint64_t address,
                                                              std::span<std::byte const> from) override
    {
        if (!isInside(address, from.size()))
            return std::unexpected { WriteError::OutsideMemory };
        for (auto const byte: from)
            _bytes.insert_or_assign(static_cast<uint32_t>(address++), byte);
        return {};
    }

    [[nodiscard]] std::expected<void, WriteError> writeWasm(WasmSpace space,
                                                            uint32_t index,
                                                            WasmBits const& value) override
    {
        auto const before = readWasm(space, index);
        if (!before.has_value())
            return std::unexpected { WriteError::NoSuchValue };
        if (before->size != value.size)
            return std::unexpected { WriteError::WrongSize };
        _values.insert_or_assign({ space, index }, value);
        return {};
    }

    [[nodiscard]] std::optional<uint64_t> functionAt(uint64_t tableIndex) override
    {
        return tableIndex < 64 ? std::optional { tableIndex * 16 } : std::nullopt;
    }

  private:
    static constexpr auto WordBytes = uint32_t { 4 };
    static constexpr auto Phases = uint32_t { 8 };

    /// How the words of the memory hang together.
    enum class Links : uint8_t
    {
        None,
        /// Nodes of 16 bytes: the address of the one before, that of the one behind, and two numbers. Any
        /// node is a list with an end of its own, too, whose size is the first number. Every 8th leads out of
        /// a varied memory.
        Chain,
        Ring, ///< The same, but every 8 of them are a circle.
        /// Nodes of 32 bytes: the addresses of two children and the parent, and numbers. The first ones have
        /// a number for the second child, and so each is also a tree of its first child, of that size.
        Tree,
        Knot, ///< The same, but nodes without children have a node above them for the second one.
    };

    /// Mixes the bits of two numbers, as the last step of MurmurHash3 does.
    [[nodiscard]] static uint32_t mixed(uint32_t left, uint32_t right) noexcept
    {
        auto bits = left ^ (right * 0x9e37'79b9U);
        bits = (bits ^ (bits >> 16U)) * 0x85eb'ca6bU;
        bits = (bits ^ (bits >> 13U)) * 0xc2b2'ae35U;
        return bits ^ (bits >> 16U);
    }

    /// How many bytes the memory has.
    [[nodiscard]] uint32_t size() const noexcept
    {
        return _memory == MadeUpMemory::LongChain ? 0x400'0000 : 0x10'0000;
    }

    [[nodiscard]] bool isInside(uint64_t address, std::size_t bytes) const noexcept
    {
        return address <= size() && bytes <= size() - address;
    }

    /// What the word at an address is, unless it was written to.
    [[nodiscard]] uint32_t wordAt(uint32_t address) const noexcept
    {
        auto const chance = mixed(_seed, address);
        // The first bytes belong to no whole node.
        if (chance % 16 < _noise || address < _phase)
            return anyWord(address, chance >> 4U);
        switch (_links)
        {
            case Links::None: break;
            case Links::Chain:
            case Links::Ring: return inChain(address, chance >> 4U);
            case Links::Tree:
            case Links::Knot: return inTree(address, chance >> 4U);
        }
        return anyWord(address, chance >> 4U);
    }

    [[nodiscard]] uint32_t inChain(uint32_t address, uint32_t chance) const noexcept
    {
        constexpr auto NodeBytes = uint32_t { 16 };
        constexpr auto RingNodes = uint32_t { 8 };
        auto const node = (address - _phase) / NodeBytes;
        auto const nodeAt = [this, node](uint32_t further) {
            auto const inRing = (node - (node % RingNodes)) + ((node + further) % RingNodes);
            return _phase + ((_links == Links::Ring ? inRing : node + further) * NodeBytes);
        };
        auto const leadsOutside = _links == Links::Chain && _memory == MadeUpMemory::Varied
                                  && (node + (_seed >> 11U)) % RingNodes == 0;
        switch ((address - _phase) % NodeBytes / WordBytes)
        {
            // Behind the last one of a ring comes the first; before the first of a chain is no node.
            case 0: return _links == Links::Ring ? nodeAt(RingNodes - 1) : nodeAt(0) - NodeBytes;
            case 1: return leadsOutside ? size() + address : nodeAt(1);
            default: return _memory == MadeUpMemory::LongChain ? 3'000'000 : 1 + (chance % 11);
        }
    }

    [[nodiscard]] uint32_t inTree(uint32_t address, uint32_t chance) const noexcept
    {
        constexpr auto NodeBytes = uint32_t { 32 };
        // They are numbered as in a heap.
        auto const node = (address - _phase) / NodeBytes;
        auto const nodeAt = [this](uint32_t number) {
            return _phase + (number * NodeBytes);
        };
        auto const hasChildren = nodeAt(2 * node) < size() / 2;
        switch ((address - _phase) % NodeBytes / WordBytes)
        {
            case 0: return hasChildren ? nodeAt(2 * node) : 0;
            case 1:
                if (address < size() / 8)
                    break;
                if (!hasChildren && _links == Links::Knot)
                    return nodeAt(node / 2);
                return hasChildren ? nodeAt((2 * node) + 1) : 0;
            case 2: return nodeAt(node / 2);
            default: break;
        }
        return 1 + (chance % 11);
    }

    /// A word that hangs together with others by chance alone.
    [[nodiscard]] uint32_t anyWord(uint32_t address, uint32_t chance) const noexcept
    {
        auto const which = chance % 16;
        auto const rest = chance >> 4U;
        if (which < 6)
            return rest % size() / 8 * 8;
        if (which == 6)
            return address;
        if (which == 7)
            return address - (address % 8) + (rest % 16 * 8);
        return which < 13 ? rest % 12 : mixed(_seed, chance);
    }

    uint32_t _seed;
    MadeUpMemory _memory;
    Links _links = Links::Chain;
    uint32_t _noise = 0; ///< How many of 16 words are none of the links.
    uint64_t _reads = 0; ///< reads().
    uint32_t _phase;     ///< Where the first node begins: variables lie at any multiple of 4.
    std::map<uint32_t, std::byte> _bytes {};                       ///< What was written to the memory.
    std::map<std::pair<WasmSpace, uint32_t>, WasmBits> _values {}; ///< What was written to locals.
};

} // namespace isoline::symbols::testing
