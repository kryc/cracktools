//
//  Util.hpp
//  CrackList
//
//  Created by Kryc on 11/08/2024.
//  Copyright © 2024 Kryc. All rights reserved.
//

#ifndef Util_hpp
#define Util_hpp

#include <bit>
#include <charconv>
#include <cstdint>
#include <gmpxx.h>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Check.hpp"
#include "UnsafeBuffer.hpp"

namespace Util
{

enum class Case
{
    Lower,
    Upper,
    Both
};

constexpr size_t MAX = std::numeric_limits<size_t>::max();

std::vector<uint8_t>
ParseHex(
    const std::string_view HexString,
    const size_t MaxBytes = MAX
);

const uint16_t
ParseHexUint16(
    const std::string_view HexString
);

const uint32_t
ParseHexUint32(
    const std::string_view HexString
);

const uint64_t
ParseHexUint64(
	const std::string_view HexString
);

const __uint128_t
ParseHexUint128(
	const std::string_view HexString
);

const size_t
ParseHexInplace(
	std::span<char> HexString,
	const size_t MaxBytes = MAX
);

std::string
ToHex(
    const uint8_t* Bytes,
    const size_t Length,
    const Case OutputCase = Case::Lower
);

std::string
ToHex(
    std::span<const uint8_t> Bytes,
    const Case OutputCase = Case::Lower
);

std::string
ToHex(
    std::string_view Value,
    const Case OutputCase = Case::Lower
);

const bool
IsHex(
    const char Character
);

const bool
IsLowerHex(
    const char Character
);

const bool
IsUpperHex(
    const char Character
);

const bool
IsHex(
    const std::string_view String
);

const bool
IsLower(
    const char Character
);

const bool
IsUpper(
    const char Character
);

// ASCII letters only; independent of the current locale.
const bool
IsAlpha(
    const char Character
);

const bool
IsNumeric(
    const char Character
);

const char
ToLower(
    const char Character
);

const char
ToUpper(
    const char Character
);

const char
ToggleCase(
    const char Character
);

const bool
IsBase64(
    const char Character
);

const bool
IsBase64(
    const std::string_view String
);

std::string
ToLower(
    const std::string_view String
);

std::string
ToUpper(
    const std::string_view String
);

// Titlecase ASCII letter runs. Every non-letter starts a new run and is preserved.
// TODO(ICU): Unicode-aware letter classification and titlecasing.
std::string
ToTitle(
    const std::string_view String
);

// Preserve empty fields, including leading/trailing/repeated separators.
// Empty input produces one empty field. Views reference String's backing storage,
// which must remain alive and unmodified for as long as the fields are used.
// Strings and literals convert to string_view; do not retain views of temporary strings.
std::vector<std::string_view>
Split(
    const std::string_view String,
    const char Separator
);

// Same field semantics as Split, but returns independent, owned string copies.
std::vector<std::string>
SplitToString(
    const std::string_view String,
    const char Separator
);

// Return an owned copy with every occurrence of Character removed.
std::string
RemoveCharacter(
    const std::string_view String,
    const char Character
);

const bool
CouldBeHexlified(
    const std::string_view Value
);

const bool
IsHexlified(
    const std::string_view Value
);

const bool
IsPrintableUTF8(
	std::span<const uint8_t> Value
);

const bool
IsPrintableUTF8(
	std::string_view Value
);

const bool
IsPrintableUTF8Hexlified(
    const std::string_view Value
);

const bool
IsPrintableASCII(
	std::span<const uint8_t> Value
);

const bool
IsPrintableASCII(
	std::string_view Value
);

const bool
IsPrintableASCIIHexlified(
    const std::string_view Value
);

const bool
IsNumeric(
    const std::string_view Value
);

const bool
IsMask(
    const std::string_view Value
);

const bool
NeedsHexlify(
    const std::string_view Value,
    const char Separator = ':',
    const bool AlwaysAscii = false
);

const std::string
Hexlify(
    const std::string_view Value
);

const std::string
ForceHexlify(
    const std::string_view Value
);

const std::string
UnHexlify(
    const std::string_view Value
);

const bool
MaybeUnHexlifyInPlace(
	std::string& Value
);

double
NumFactor(
    const double Value,
    std::string& HumanFactor
);

mpz_class
NumFactor(
    const mpz_class Value,
    std::string& HumanFactor
);

__uint128_t
NumFactor(
    const __uint128_t Value,
    std::string& HumanFactor
);

const double
SizeFactor(
    const double SizeBytes,
    std::string& HumanFactor
);

// Non-asserting numeric conversion using from_chars' decimal integer/general float
// syntax. Requires full consumption; empty input, invalid text and overflow fail.
// Leading whitespace and '+' are not accepted. Zero is a valid parsed value.
template <typename T>
std::optional<T>
TryParseNumber(
    const std::string_view String
)
{
    if (String.empty()) return std::nullopt;
    T result{};
    const auto parsed = std::from_chars(String.begin(), String.end(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != String.end()) return std::nullopt;
    return result;
}

template <typename T>
const T
ParseNumber(
    const std::string_view String
)
{
    T result{};
#pragma clang unsafe_buffer_usage begin
    auto success = std::from_chars(
        String.data(),
        String.data() + String.size(),
        result
    );
#pragma clang unsafe_buffer_usage end
    CHECKA(success.ec == std::errc(), "Failed to parse number from string");
    return result;
}

const __uint128_t
CalculateKeyspaceForMask(
    const std::string_view Mask
);

std::optional<std::string>
GetMask(
    const std::string_view Word
);

const bool
IsValidEmail(
    const std::string_view Email
);

const bool
IsLikelyValidEmail(
	const std::string_view Email
);

const bool
IsValidUsername(
    const std::string_view Username
);

const bool
IsValidUsernameOrEmail(
    const std::string_view Input
);

const bool
IsValidIPv4(
    const std::string_view IPv4
);

const bool
IsAlphanumeric(
    const std::string_view Value,
    const Case CharCase = Case::Both
);

const bool
IsNumericString(
    const std::string_view Value
);

const bool
IsLikelyDateString(
    const std::string_view Value
);

const bool
CouldBeHashHex(
    const std::string_view Value
);

const bool
IsRadix64(
	const char Character
);

const bool
IsRadix64(
	const std::string_view Value
);

const bool
CouldBeCryptHash(
    const std::string_view Value,
    const bool Permissive = false
);

const bool
IsLikelyValidHash(
    const std::string_view Value
);

constexpr size_t
BitWidth128(__uint128_t Value)
{
    if (Value == 0) return 0;
    const uint64_t hi = static_cast<uint64_t>(Value >> 64);
    if (hi != 0) return 64 + std::bit_width(hi);
    return std::bit_width(static_cast<uint64_t>(Value));
}

constexpr __uint128_t
Byteswap128(__uint128_t Value)
{
    const uint64_t hi = std::byteswap(static_cast<uint64_t>(Value));
    const uint64_t lo = std::byteswap(static_cast<uint64_t>(Value >> 64));
    return (static_cast<__uint128_t>(hi) << 64) | lo;
}

std::string
Uint128ToString(__uint128_t Value);

mpz_class
ToMpz(
    const uint64_t Value
);

mpz_class
ToMpz(
    const __uint128_t Value
);

uint64_t
MpzToUint64(
    const mpz_class& Value
);

__uint128_t
MpzToUint128(
    const mpz_class& Value
);

float
HalfToFloat(
    const uint16_t Bits
);

bool
IsValidUnicodeScalar(
    const uint32_t Codepoint
);

void
AppendUTF8(
    std::string& Output,
    const uint32_t Codepoint
);

std::optional<std::vector<uint32_t>>
DecodeUTF8(
    const std::string_view Text
);

} // namespace Util

#endif /* Util_hpp */