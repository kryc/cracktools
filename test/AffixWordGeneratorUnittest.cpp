#include <gtest/gtest.h>

#include <bit>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <tuple>
#include <vector>

#include <gmpxx.h>

#include "AffixWordGenerator.hpp"
#include "MarkovWordGenerator.hpp"
#include "WordGenerator.hpp"

namespace {

void
WriteLe16(
    std::ofstream& Out,
    uint16_t Value
)
{
    const char Bytes[2] = {
        static_cast<char>(Value & 0xFFU),
        static_cast<char>((Value >> 8) & 0xFFU),
    };
    Out.write(Bytes, 2);
}

void
WriteLe32(
    std::ofstream& Out,
    uint32_t Value
)
{
    const char Bytes[4] = {
        static_cast<char>(Value & 0xFFU),
        static_cast<char>((Value >> 8) & 0xFFU),
        static_cast<char>((Value >> 16) & 0xFFU),
        static_cast<char>((Value >> 24) & 0xFFU),
    };
    Out.write(Bytes, 4);
}

void
WriteLe64(
    std::ofstream& Out,
    uint64_t Value
)
{
    WriteLe32(Out, static_cast<uint32_t>(Value & 0xFFFFFFFFULL));
    WriteLe32(Out, static_cast<uint32_t>((Value >> 32) & 0xFFFFFFFFULL));
}

struct TempFile
{
    std::filesystem::path Path;

    explicit TempFile(std::string_view Name)
        : Path(std::filesystem::temp_directory_path() / Name)
    {}

    ~TempFile()
    {
        std::error_code Ec;
        std::filesystem::remove(Path, Ec);
    }
};

void
WriteFp32Model(
    const std::filesystem::path& Path,
    const std::vector<std::tuple<uint32_t, uint32_t, float>>& Transitions
)
{
    std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(Out.is_open());
    Out.write("PYMK", 4);
    Out.put(static_cast<char>(1));
    Out.put(static_cast<char>(0));
    WriteLe16(Out, 0);
    WriteLe64(Out, Transitions.size());
    for (const auto& [Src, Dst, Prob] : Transitions)
    {
        WriteLe32(Out, Src);
        WriteLe32(Out, Dst);
        WriteLe32(Out, std::bit_cast<uint32_t>(Prob));
    }
    Out.close();
}

} // namespace

TEST(AffixWordGeneratorTest, PassthroughWithoutAffixes)
{
    AffixWordGenerator<WordGenerator> Gen(WordGenerator("ab"));
    EXPECT_EQ(Gen.GetAffixCount(), 1u);
    EXPECT_EQ(Gen.WordLengthIndex64(1), 0u);
    EXPECT_EQ(Gen.WordLengthIndex64(2), 2u);
    EXPECT_EQ(Gen.WordLengthIndex64(3), 6u);

    for (uint64_t i = 0; i < 14; ++i)
    {
        const std::string Word = Gen.Generate(i);
        EXPECT_EQ(Word, WordGenerator::GenerateWord(i, "ab"));
        EXPECT_EQ(Gen.Parse64(Word), i);
    }
}

TEST(AffixWordGeneratorTest, CyclesMultiplePrefixesAndPostfixes)
{
    AffixWordGenerator<WordGenerator> Gen(
        WordGenerator("ab"),
        std::vector<std::string>{"p1_", "p2_"},
        std::vector<std::string>{"_s1", "_s2", "_s3"}
    );

    EXPECT_EQ(Gen.GetAffixCount(), 6u);
    // Base charset "ab": len 1 has 2 words -> 2 * 6 = 12 affixed words.
    // len 2 has 4 words -> 4 * 6 = 24 affixed words (ends at 36).
    EXPECT_EQ(Gen.WordLengthIndex64(1), 0u);
    EXPECT_EQ(Gen.WordLengthIndex64(2), 12u);
    EXPECT_EQ(Gen.WordLengthIndex64(3), 36u);

    // First base word "a" cycles all 6 affix combinations.
    EXPECT_EQ(Gen.Generate(uint64_t(0)), "p1_a_s1");
    EXPECT_EQ(Gen.Generate(uint64_t(1)), "p1_a_s2");
    EXPECT_EQ(Gen.Generate(uint64_t(2)), "p1_a_s3");
    EXPECT_EQ(Gen.Generate(uint64_t(3)), "p2_a_s1");
    EXPECT_EQ(Gen.Generate(uint64_t(4)), "p2_a_s2");
    EXPECT_EQ(Gen.Generate(uint64_t(5)), "p2_a_s3");
    // Second base word "b".
    EXPECT_EQ(Gen.Generate(uint64_t(6)), "p1_b_s1");
    // First length-2 base word "aa" at index 12.
    EXPECT_EQ(Gen.Generate(uint64_t(12)), "p1_aa_s1");

    // Full bijection across lengths 1 and 2 for 64/128/mpz and reversed overloads.
    for (uint64_t i = 0; i < 36; ++i)
    {
        const std::string Word = Gen.Generate(i);
        EXPECT_EQ(Gen.Parse64(Word), i);
        EXPECT_EQ(Gen.Parse128(Word), static_cast<__uint128_t>(i));
        EXPECT_EQ(Gen.Parse(Word), mpz_class(static_cast<unsigned long>(i)));

        const std::string Rev = Gen.GenerateReversed(i);
        EXPECT_EQ(Gen.ParseReversed64(Rev), i);
        EXPECT_EQ(Gen.ParseReversed128(Rev), static_cast<__uint128_t>(i));
        EXPECT_EQ(Gen.ParseReversed(Rev), mpz_class(static_cast<unsigned long>(i)));
    }

    EXPECT_EQ(Gen.Parse("invalid"), mpz_class(-1));
    EXPECT_EQ(Gen.Parse("p1__s1"), mpz_class(-1)); // Empty core is invalid.
}

TEST(AffixWordGeneratorTest, SpanGenerateIncludesAffixes)
{
    AffixWordGenerator<WordGenerator> Gen(WordGenerator("ab"), "pre_", "_post");
    std::string Buf(32, '\0');

    const uint64_t Idx = Gen.WordLengthIndex64(2) + 1; // "ba"
    const size_t Len = Gen.Generate(std::span<char>(Buf), Idx);
    ASSERT_EQ(Len, 11u);
    EXPECT_EQ(Buf.substr(0, Len), "pre_ba_post");
    EXPECT_EQ(Gen.Parse64(Buf.substr(0, Len)), Idx);

    const size_t RevLen = Gen.GenerateReversed(std::span<char>(Buf), Idx);
    ASSERT_EQ(RevLen, 11u);
    EXPECT_EQ(Buf.substr(0, RevLen), "pre_ab_post");
    EXPECT_EQ(Gen.ParseReversed64(Buf.substr(0, RevLen)), Idx);

    // Too-small buffer fails cleanly.
    std::string SmallBuf(8, '\0');
    EXPECT_EQ(Gen.Generate(std::span<char>(SmallBuf), Idx), static_cast<size_t>(-1));
}

TEST(AffixWordGeneratorTest, WrapsMarkovWordGenerator)
{
    TempFile File("affix_test_markov.markov");
    WriteFp32Model(File.Path, {
        {'a', 'b', 1.0f},
        {'b', 'z', 1.0f},
    });

    MarkovWordGenerator Markov(File.Path.string());
    ASSERT_TRUE(Markov.LoadModel());

    AffixWordGenerator<MarkovWordGenerator> Gen(
        std::move(Markov),
        std::vector<std::string>{"", "!"},
        std::vector<std::string>{"1", "2"}
    );
    Gen.SetMinLength(3);
    Gen.SetMaxLength(3);

    // Only one length-3 base word ("abz"), cycled across 2 * 2 = 4 affix pairs.
    EXPECT_EQ(Gen.GenerateWord(), "abz1");
    EXPECT_EQ(Gen.GenerateWord(), "abz2");
    EXPECT_EQ(Gen.GenerateWord(), "!abz1");
    EXPECT_EQ(Gen.GenerateWord(), "!abz2");
    EXPECT_EQ(Gen.GenerateWord(), "");

    // Out-of-range index returns "" rather than prefix + postfix.
    const uint64_t PastEnd = Gen.WordLengthIndex64(4);
    EXPECT_EQ(Gen.Generate(PastEnd), "");

    // Verify Parse handles overlapping empty and non-empty prefixes ("", "!").
    const uint64_t Len3Start = Gen.WordLengthIndex64(3);
    EXPECT_EQ(Gen.Parse64("abz1"), Len3Start + 0);
    EXPECT_EQ(Gen.Parse64("abz2"), Len3Start + 1);
    EXPECT_EQ(Gen.Parse64("!abz1"), Len3Start + 2);
    EXPECT_EQ(Gen.Parse64("!abz2"), Len3Start + 3);
}

TEST(AffixWordGeneratorTest, DetectsFilepathAndReadsLines)
{
    TempFile PrefixFile("affix_test_prefixes.txt");
    {
        std::ofstream Out(PrefixFile.Path, std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(Out.is_open());
        Out << "pre1_\r\npre2_\n";
    }

    TempFile PostfixFile("affix_test_postfixes.txt");
    {
        std::ofstream Out(PostfixFile.Path, std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(Out.is_open());
        Out << "_1\n_2\r\n";
    }

    AffixWordGenerator<WordGenerator> Gen(WordGenerator("ab"));
    ASSERT_TRUE(Gen.AddPrefixOrFile(PrefixFile.Path.string()));
    ASSERT_TRUE(Gen.AddPostfixOrFile(PostfixFile.Path.string()));
    ASSERT_TRUE(Gen.AddPostfixOrFile("_lit"));

    EXPECT_EQ(Gen.GetPrefixCount(), 2u);
    EXPECT_EQ(Gen.GetPostfixCount(), 3u);
    EXPECT_EQ(Gen.GetAffixCount(), 6u);

    EXPECT_EQ(Gen.Generate(uint64_t(0)), "pre1_a_1");
    EXPECT_EQ(Gen.Generate(uint64_t(1)), "pre1_a_2");
    EXPECT_EQ(Gen.Generate(uint64_t(2)), "pre1_a_lit");
    EXPECT_EQ(Gen.Generate(uint64_t(3)), "pre2_a_1");
    EXPECT_EQ(Gen.Generate(uint64_t(4)), "pre2_a_2");
    EXPECT_EQ(Gen.Generate(uint64_t(5)), "pre2_a_lit");

    for (uint64_t i = 0; i < 12; ++i)
    {
        EXPECT_EQ(Gen.Parse64(Gen.Generate(i)), i);
    }
}
