#ifndef MappedWord_hpp
#define MappedWord_hpp

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "Check.hpp"
#include "UnsafeBuffer.hpp"
#include "Util.hpp"
#include "fnv_scalar.h"

namespace Wordlist::detail
{

// Borrowed word: the mapping (or other raw storage) must remain alive and
// unmodified for this object's entire use. Copies borrow the same storage.
// Valid, nonempty $HEX[...] input is interpreted on demand; malformed and empty
// wrappers remain literal text. Decoding is not recursive. No operation
// materializes an owned string or retains interpretation metadata.
class MappedWord
{
public:
    MappedWord() noexcept = default;

    explicit MappedWord(const std::string_view Raw) noexcept
        : m_Raw(Raw)
    {
    }

    [[nodiscard]] bool IsHex() const noexcept
    {
        return Util::IsHexlified(m_Raw);
    }

    [[nodiscard]] std::string_view Raw() const noexcept
    {
        return m_Raw;
    }

    [[nodiscard]] size_t Size() const noexcept
    {
        const size_t rawSize = m_Raw.size();
        return IsHex() ? (rawSize - 6) / 2 : rawSize;
    }

    // Index must be less than Size(). Bytes are unsigned, including plain input.
    [[nodiscard]] uint8_t Byte(const size_t Index) const noexcept
    {
        const auto raw = Raw();
        const bool hex = IsHex();
        DCHECK(Index < (hex ? (raw.size() - 6) / 2 : raw.size()));
        return ReadByte(raw, hex, Index);
    }

    // Canonical FNV-1a 64-bit hash of logical bytes, independent of input spelling.
    [[nodiscard]] uint64_t Hash() const noexcept
    {
        uint64_t hash = Fnv1a_64InitScalar();
        const auto raw = Raw();
        const bool hex = IsHex();
        if (!hex)
        {
            const auto bytes = cracktools::AsBytes(raw);
            return Fnv1a_64UpdateScalar(hash, bytes.data(), bytes.size());
        }
        const size_t size = (raw.size() - 6) / 2;
        for (size_t i = 0; i < size; ++i)
        {
            hash = Fnv1a_64UpdateByte(hash, ReadByte(raw, hex, i));
        }
        return hash;
    }

    // Unsigned logical-byte lexicographic order; returns negative, zero, positive.
    [[nodiscard]] int Compare(const MappedWord& Other) const noexcept
    {
        const auto raw = Raw();
        const auto otherRaw = Other.Raw();
        const bool hex = IsHex();
        const bool otherHex = Other.IsHex();
        if (!hex && !otherHex) return raw.compare(otherRaw);

        const size_t size = hex ? (raw.size() - 6) / 2 : raw.size();
        const size_t otherSize = otherHex ? (otherRaw.size() - 6) / 2 : otherRaw.size();
        const size_t common = std::min(size, otherSize);
        for (size_t i = 0; i < common; ++i)
        {
            const auto byte = ReadByte(raw, hex, i);
            const auto otherByte = ReadByte(otherRaw, otherHex, i);
            if (byte != otherByte) return byte < otherByte ? -1 : 1;
        }
        return size < otherSize ? -1 : (size > otherSize ? 1 : 0);
    }

    [[nodiscard]] bool Less(const MappedWord& Other) const noexcept
    {
        return Compare(Other) < 0;
    }

    [[nodiscard]] bool Equal(const MappedWord& Other) const noexcept
    {
        return Compare(Other) == 0;
    }

private:
    // Only called for characters already validated by Util::IsHexlified.
    static uint8_t Nibble(const char Character) noexcept
    {
        const auto byte = static_cast<uint8_t>(Character);
        return static_cast<uint8_t>(byte <= '9' ? byte - '0' :
            (byte | 0x20u) - 'a' + 10u);
    }

    static uint8_t ReadByte(const std::string_view Raw, const bool Hex,
        const size_t Index) noexcept
    {
        if (!Hex) return static_cast<uint8_t>(Raw[Index]);
        const size_t offset = 5 + Index * 2;
        return static_cast<uint8_t>((Nibble(Raw[offset]) << 4) |
            Nibble(Raw[offset + 1]));
    }

    std::string_view m_Raw;
};

static_assert(sizeof(MappedWord) == sizeof(std::string_view),
    "MappedWord should contain only a view");

} // namespace Wordlist::detail

#endif /* MappedWord_hpp */