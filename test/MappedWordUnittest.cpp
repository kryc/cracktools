#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "../src/MappedWord.hpp"
#include "../src/Util.hpp"
#include "fnv_scalar.h"

namespace
{
using Wordlist::detail::MappedWord;

// Representation check only: these tests do not instrument allocations or time.
static_assert(sizeof(MappedWord) == sizeof(std::string_view));
static_assert(std::is_trivially_copyable_v<MappedWord>);
static_assert(std::is_nothrow_constructible_v<MappedWord, std::string_view>);

uint64_t ReferenceHash(const std::string_view Bytes)
{
    const auto Data = cracktools::AsBytes(Bytes);
    return Fnv1a_64UpdateScalar(Fnv1a_64InitScalar(), Data.data(), Data.size());
}

std::string UpperHex(const std::string_view Bytes)
{
    auto Result = Util::ForceHexlify(Bytes);
    for (size_t i = 5; i + 1 < Result.size(); ++i)
        if (Result[i] >= 'a' && Result[i] <= 'f') Result[i] -= 'a' - 'A';
    return Result;
}

void ExpectWord(const std::string_view Raw)
{
    // Decode exactly once, independently of MappedWord's byte reader.
    const auto Logical = Util::UnHexlify(Raw);
    const MappedWord Word(Raw);
    EXPECT_EQ(Word.Raw().data(), Raw.data());
    EXPECT_EQ(Word.Raw(), Raw);
    EXPECT_EQ(Word.IsHex(), Util::IsHexlified(Raw));
    ASSERT_EQ(Word.Size(), Logical.size());
    for (size_t i = 0; i < Logical.size(); ++i)
        EXPECT_EQ(Word.Byte(i), static_cast<uint8_t>(Logical[i]));
    EXPECT_EQ(Word.Hash(), ReferenceHash(Logical));
}

void ExpectPair(const std::string_view LeftRaw, const std::string_view RightRaw)
{
    const auto LeftLogical = Util::UnHexlify(LeftRaw);
    const auto RightLogical = Util::UnHexlify(RightRaw);
    const int Expected = LeftLogical.compare(RightLogical);
    MappedWord Left(LeftRaw);
    MappedWord Right(RightRaw);
    EXPECT_EQ(Left.Compare(Right) < 0, Expected < 0);
    EXPECT_EQ(Left.Compare(Right) > 0, Expected > 0);
    EXPECT_EQ(Left.Equal(Right), Expected == 0);
    EXPECT_EQ(Left.Less(Right), Expected < 0);
    if (Expected == 0) EXPECT_EQ(Left.Hash(), Right.Hash());
}

std::vector<std::string> EdgeCases()
{
    return {"", "A", "$HEX[41]", "$HEX[4a]", "$HEX[4A]", "$HEX[]",
        "$HEX[0]", "$HEX[zz]", "$HEX[41", "$HEX[41]suffix", "$hex[41]",
        "$HEX[ 41]", "$HEX[414]", "$HEX[00]", "$HEX[0000]",
        "$HEX[244845585b34315d]", // One decode yields literal $HEX[41], not A.
        "$HEX[244845585b5d]", "$HEX[244845585b7a7a5d]",
        "a:", ":", "a ", "a\t", "a\r", "a\n", "a\v", "a\f", " a",
        "\xc2\xa9", "\xc3\xa9", "\xe2\x82\xac", "\xf0\x9f\x98\x80",
        "\xef\xb7\x90", "\xef\xbf\xbe", "\xef\xbf\xbf", // Noncharacters.
        "\xf4\x8f\xbf\xbf", "\xee\x80\x80", "\xf3\xb0\x80\x80", // PUA.
        "\xed\xa0\x80", "\xed\xbf\xbf", // Surrogates.
        "\xc2\x80", "\xc2\x85", "\x7f", "\xff", "\xc0\xaf",
        "\xe2\x82", "\xf4\x90\x80\x80", std::string(1, '\0'),
        std::string(2, '\0'), std::string("A\0B", 3)};
}
}

TEST(MappedWordTest, DefaultAndCopiesBorrowExactBackingIncludingSubviews)
{
    MappedWord Empty;
    EXPECT_TRUE(Empty.Raw().empty());
    EXPECT_EQ(Empty.Size(), 0u);
    EXPECT_FALSE(Empty.IsHex());
    EXPECT_EQ(Empty.Hash(), ReferenceHash(""));

    const std::string Backing = "prefix$HEX[4100]suffix";
    const auto Subview = std::string_view(Backing).substr(6, 10);
    MappedWord Word(Subview);
    const MappedWord Copy = Word;
    EXPECT_EQ(Word.Raw().data(), Subview.data());
    EXPECT_EQ(Copy.Raw().data(), Subview.data());
    EXPECT_EQ(Copy.Raw(), "$HEX[4100]");
    EXPECT_TRUE(Word.Equal(Copy));
    ExpectWord(std::string_view(Backing));
    ExpectWord(Subview);
}

TEST(MappedWordTest, ViewOnlyRepresentationDerivesHexOnEachCallAndCopiesBorrowStorage)
{
    const std::string Source = "$HEX[413a]";
    const MappedWord Word(Source);
    const MappedWord Copy = Word;
    MappedWord Assigned;
    Assigned = Copy;
    EXPECT_EQ(Word.Raw().data(), Source.data());
    EXPECT_EQ(Word.Raw().size(), Source.size());
    for (const auto& Borrowed : {Word, Copy, Assigned})
    {
        EXPECT_EQ(Borrowed.Raw().data(), Source.data());
        EXPECT_EQ(Borrowed.Raw().size(), Source.size());
        for (size_t i = 0; i < 3; ++i)
        {
            EXPECT_EQ(Borrowed.IsHex(), Util::IsHexlified(Borrowed.Raw()));
            EXPECT_TRUE(Borrowed.IsHex());
            EXPECT_EQ(Borrowed.Size(), 2u);
            EXPECT_EQ(Borrowed.Byte(0), static_cast<uint8_t>('A'));
            EXPECT_EQ(Borrowed.Byte(1), static_cast<uint8_t>(':'));
            EXPECT_EQ(Borrowed.Hash(), ReferenceHash("A:"));
            EXPECT_TRUE(Borrowed.Equal(MappedWord("A:")));
        }
    }
    EXPECT_EQ(sizeof(MappedWord), sizeof(std::string_view));
    EXPECT_TRUE(std::is_trivially_copyable_v<MappedWord>);
}

TEST(MappedWordTest, HexRecognitionDependsOnValidNonemptyPayloadNotPrintability)
{
    for (const std::string_view Raw : {"$HEX[00]", "$HEX[ff]", "$HEX[FF]",
        "$HEX[410a]", "$HEX[c3a9]"})
    {
        SCOPED_TRACE(Raw);
        EXPECT_TRUE(MappedWord(Raw).IsHex());
        ExpectWord(Raw);
    }
    for (const std::string_view Raw : {"", "$HEX[]", "$HEX[0]", "$HEX[gg]",
        "$HEX[414]", "$HEX[41", "$HEX[41]]", "$hex[41]", "$HEX[ 41]"})
    {
        SCOPED_TRACE(Raw);
        EXPECT_FALSE(MappedWord(Raw).IsHex());
        EXPECT_EQ(MappedWord(Raw).Size(), Raw.size());
        ExpectWord(Raw);
    }
    ExpectPair("A", "$HEX[41]");
    EXPECT_TRUE(MappedWord("A").Equal(MappedWord("$HEX[41]")));
    EXPECT_EQ(MappedWord("A").Hash(), MappedWord("$HEX[41]").Hash());
}

TEST(MappedWordTest, EveryByteHasCanonicalPlainLowerAndUpperHexSemantics)
{
    std::string AllBytes;
    for (unsigned int Byte = 0; Byte < 256; ++Byte)
    {
        SCOPED_TRACE(Byte);
        const std::string Plain(1, static_cast<char>(Byte));
        const auto Lower = Util::ForceHexlify(Plain);
        const auto Upper = UpperHex(Plain);
        ExpectWord(Plain);
        ExpectWord(Lower);
        ExpectWord(Upper);
        ExpectPair(Plain, Lower);
        ExpectPair(Upper, Plain);
        AllBytes += Plain;
    }
    ExpectWord(AllBytes);
    ExpectWord(Util::ForceHexlify(AllBytes));
    ExpectWord(UpperHex(AllBytes));
    ExpectPair(AllBytes, UpperHex(AllBytes));
}

TEST(MappedWordTest, AllTwoBytePayloadsIncludeUtf8ControlsAndBinary)
{
    for (unsigned int First = 0; First < 256; ++First)
    {
        SCOPED_TRACE(First);
        for (unsigned int Second = 0; Second < 256; ++Second)
        {
            SCOPED_TRACE(Second);
            std::string Plain;
            Plain.push_back(static_cast<char>(First));
            Plain.push_back(static_cast<char>(Second));
            const auto Hex = Util::ForceHexlify(Plain);
            ExpectWord(Plain);
            ExpectWord(Hex);
            ExpectPair(Plain, Hex);
        }
    }
}

TEST(MappedWordTest, LogicalBytesAndPairwiseOrderingCoverLiteralAndUnicodeEdges)
{
    auto Cases = EdgeCases();
    const size_t Originals = Cases.size();
    for (size_t i = 0; i < Originals; ++i)
    {
        const auto Logical = Util::UnHexlify(Cases[i]);
        Cases.push_back(Util::ForceHexlify(Logical));
        Cases.push_back(UpperHex(Logical));
    }
    for (const auto& Raw : Cases)
    {
        SCOPED_TRACE(Util::ForceHexlify(Raw));
        ExpectWord(Raw);
        for (const auto& Other : Cases) ExpectPair(Raw, Other);
    }

    MappedWord Short("$HEX[00]");
    MappedWord Long("$HEX[0000]");
    EXPECT_TRUE(Short.Less(Long));
    EXPECT_FALSE(Long.Less(Short));
    EXPECT_EQ(Short.Size(), 1u);
    EXPECT_EQ(Long.Size(), 2u);
    EXPECT_EQ(Short.Byte(0), 0u);
    EXPECT_EQ(Long.Byte(1), 0u);
    EXPECT_FALSE(MappedWord("$HEX[244845585b34315d]").Equal(MappedWord("A")));
    EXPECT_TRUE(MappedWord("$HEX[]").Equal(MappedWord("$HEX[244845585b5d]")));
}

TEST(MappedWordTest, Deterministic256CaseCorpusMatchesVirtualHashAndComparators)
{
    auto Seeds = EdgeCases();
    std::vector<std::string> Cases;
    uint32_t State = UINT32_C(0x73a91c5d);
    const auto Next = [&]() {
        State = State * UINT32_C(1664525) + UINT32_C(1013904223);
        return State;
    };
    for (size_t i = 0; i < 256; ++i)
    {
        std::string Raw;
        if (i < Seeds.size()) Raw = Seeds[i];
        else
        {
            const size_t Length = Next() % 65;
            for (size_t j = 0; j < Length; ++j)
                Raw.push_back(static_cast<char>(Next() >> 24));
        }
        const auto Logical = Util::UnHexlify(Raw);
        Cases.push_back(Raw);
        Cases.push_back(Util::ForceHexlify(Logical));
        Cases.push_back(UpperHex(Logical));
    }
    ASSERT_EQ(Cases.size(), 256u * 3);
    for (size_t i = 0; i < Cases.size(); ++i)
    {
        SCOPED_TRACE(i);
        ExpectWord(Cases[i]);
        for (size_t j = 0; j < Cases.size(); ++j)
        {
            SCOPED_TRACE(j);
            ExpectPair(Cases[i], Cases[j]);
        }
    }
}