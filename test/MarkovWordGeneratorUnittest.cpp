#include <gtest/gtest.h>

#include <bit>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <vector>

#include <gmpxx.h>

#include "MarkovWordGenerator.hpp"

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
    const std::vector<std::tuple<uint32_t, uint32_t, float>>& Transitions,
    const char Magic[4] = "PYMK",
    uint8_t Version = 1,
    uint8_t Flags = 0,
    uint16_t Reserved = 0
)
{
    std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(Out.is_open());
    Out.write(Magic, 4);
    Out.put(static_cast<char>(Version));
    Out.put(static_cast<char>(Flags));
    WriteLe16(Out, Reserved);
    WriteLe64(Out, Transitions.size());
    for (const auto& [Src, Dst, Prob] : Transitions)
    {
        WriteLe32(Out, Src);
        WriteLe32(Out, Dst);
        WriteLe32(Out, std::bit_cast<uint32_t>(Prob));
    }
    Out.close();
}

void
WriteFp16Model(
    const std::filesystem::path& Path,
    const std::vector<std::tuple<uint32_t, uint32_t, uint16_t>>& Transitions
)
{
    std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(Out.is_open());
    Out.write("PYMK", 4);
    Out.put(static_cast<char>(1));
    Out.put(static_cast<char>(1));
    WriteLe16(Out, 0);
    WriteLe64(Out, Transitions.size());
    for (const auto& [Src, Dst, HalfProb] : Transitions)
    {
        WriteLe32(Out, Src);
        WriteLe32(Out, Dst);
        WriteLe16(Out, HalfProb);
    }
    Out.close();
}

} // namespace

TEST(MarkovWordGeneratorTest, DeterministicChainFp32)
{
    TempFile File("markov_test_chain_fp32.markov");
    WriteFp32Model(File.Path, {
        {'a', 'b', 1.0f},
        {'b', 'c', 1.0f},
        {'c', 'a', 1.0f},
    });

    MarkovWordGenerator Gen(File.Path.string());
    ASSERT_TRUE(Gen.LoadModel());
    EXPECT_TRUE(Gen.IsLoaded());

    // 3 words of every length:
    // len 1: a, b, c (indices 0, 1, 2)
    // len 2: ab, bc, ca (indices 3, 4, 5)
    // len 3: abc, bca, cab (indices 6, 7, 8)
    EXPECT_EQ(Gen.WordLengthIndex64(1), 0u);
    EXPECT_EQ(Gen.WordLengthIndex64(2), 3u);
    EXPECT_EQ(Gen.WordLengthIndex64(3), 6u);
    EXPECT_EQ(Gen.WordLengthIndex64(4), 9u);

    EXPECT_EQ(Gen.Generate(uint64_t(0)), "a");
    EXPECT_EQ(Gen.Generate(uint64_t(3)), "ab");
    EXPECT_EQ(Gen.Generate(uint64_t(6)), "abc");
    EXPECT_EQ(Gen.GenerateReversed(uint64_t(6)), "cba");

    for (uint64_t i = 0; i < 15; ++i)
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
}

TEST(MarkovWordGeneratorTest, TerminalCharacterExhaustion)
{
    TempFile File("markov_test_terminal.markov");
    WriteFp32Model(File.Path, {
        {'a', 'b', 1.0f},
        {'b', 'z', 1.0f},
    });

    MarkovWordGenerator Gen(File.Path.string());
    ASSERT_TRUE(Gen.LoadModel());

    // len 1: 2 words (a, b); len 2: 2 words (ab, bz); len 3: 1 word (abz); len 4+: 0 words
    EXPECT_EQ(Gen.WordLengthIndex64(1), 0u);
    EXPECT_EQ(Gen.WordLengthIndex64(2), 2u);
    EXPECT_EQ(Gen.WordLengthIndex64(3), 4u);
    EXPECT_EQ(Gen.WordLengthIndex64(4), 5u);
    EXPECT_EQ(Gen.WordLengthIndex64(5), 5u);

    EXPECT_EQ(Gen.Generate(uint64_t(4)), "abz");
    EXPECT_EQ(Gen.Parse64("abz"), 4u);
    EXPECT_EQ(Gen.Generate(uint64_t(5)), "");
    EXPECT_EQ(Gen.Parse("zz"), mpz_class(-1));
}

TEST(MarkovWordGeneratorTest, Fp16ModelAndSubnormal)
{
    TempFile File("markov_test_fp16.markov");
    // 0x3C00 = 1.0, 0x3800 = 0.5, 0x0001 = 2^-24 (smallest positive subnormal)
    WriteFp16Model(File.Path, {
        {'a', 'b', 0x3800},
        {'a', 'c', 0x0001},
        {'b', 'a', 0x3C00},
    });

    MarkovWordGenerator Gen(File.Path.string());
    ASSERT_TRUE(Gen.LoadModel());

    // Highest-probability 6-character word starts at WordLengthIndex(6).
    const uint64_t Len6Start = Gen.WordLengthIndex64(6);
    const std::string Best6 = Gen.Generate(Len6Start);
    EXPECT_EQ(Best6.size(), 6u);
    EXPECT_EQ(Gen.Parse64(Best6), Len6Start);
    // 'ab' / 'ba' transitions have level 1/0, whereas 'ac' has level 15 (clamped).
    EXPECT_TRUE(Best6 == "ababab" || Best6 == "bababa");
}

TEST(MarkovWordGeneratorTest, ProbabilityOrderedEnumerationAndBijection)
{
    TempFile File("markov_test_order.markov");
    WriteFp32Model(File.Path, {
        {'a', 'b', 0.9f},
        {'a', 'c', 0.1f},
        {'b', 'a', 0.8f},
        {'b', 'c', 0.2f},
    });

    MarkovWordGenerator Gen(File.Path.string());
    Gen.SetMinLength(2);
    Gen.SetMaxLength(2);
    ASSERT_TRUE(Gen.LoadModel());

    std::vector<std::string> Words;
    while (true)
    {
        std::string Word = Gen.GenerateWord();
        if (Word.empty())
        {
            break;
        }
        Words.push_back(std::move(Word));
    }

    // All 4 valid 2-character words must be emitted without duplicates.
    ASSERT_EQ(Words.size(), 4u);
    // High-probability transitions ('ab', 'ba') must precede low-probability ones ('bc', 'ac').
    EXPECT_TRUE(Words[0] == "ab" || Words[0] == "ba");
    EXPECT_TRUE(Words[1] == "ab" || Words[1] == "ba");
    EXPECT_NE(Words[0], Words[1]);
    EXPECT_TRUE(Words[2] == "bc" || Words[2] == "ac");
    EXPECT_TRUE(Words[3] == "bc" || Words[3] == "ac");
    EXPECT_NE(Words[2], Words[3]);

    // Sequential GenerateWord() matches random-access Generate(i) and Parse(w) == i.
    const uint64_t StartIdx = Gen.WordLengthIndex64(2);
    for (size_t k = 0; k < Words.size(); ++k)
    {
        EXPECT_EQ(Gen.Generate(StartIdx + k), Words[k]);
        EXPECT_EQ(Gen.Parse64(Words[k]), StartIdx + k);
    }

    // Reset replays the exact same deterministic sequence.
    Gen.Reset();
    EXPECT_EQ(Gen.GenerateWord(), Words[0]);
    EXPECT_EQ(Gen.GenerateWord(), Words[1]);
}

TEST(MarkovWordGeneratorTest, StartCharacterPrefersHighStationaryRank)
{
    TempFile File("markov_test_start_rank.markov");
    // 'a' is a hub receiving transitions from 'b', 'c', and 'd'; 'q' is an isolated self-loop.
    WriteFp32Model(File.Path, {
        {'a', 'b', 0.4f},
        {'a', 'c', 0.3f},
        {'a', 'd', 0.3f},
        {'b', 'a', 1.0f},
        {'c', 'a', 1.0f},
        {'d', 'a', 1.0f},
        {'q', 'q', 1.0f},
    });

    MarkovWordGenerator Gen(File.Path.string());
    ASSERT_TRUE(Gen.LoadModel());

    // Index 0 (most probable length-1 word) should be the highest stationary-rank character ('a').
    EXPECT_EQ(Gen.Generate(uint64_t(0)), "a");
}

TEST(MarkovWordGeneratorTest, DirectRandomAccessLargeIndex)
{
    TempFile File("markov_test_large_index.markov");
    // 2-symbol complete graph => 2^L words of length L.
    // For L = 80, keyspace > 2^80 (exceeds uint64_t, exercises __uint128_t and mpz_class).
    WriteFp32Model(File.Path, {
        {'a', 'a', 0.7f},
        {'a', 'b', 0.3f},
        {'b', 'a', 0.6f},
        {'b', 'b', 0.4f},
    });

    MarkovWordGenerator Gen(File.Path.string());
    ASSERT_TRUE(Gen.LoadModel());

    const mpz_class Len80Start = Gen.WordLengthIndex(80);
    const mpz_class Len80End = Gen.WordLengthIndex(81);
    mpz_class ExpectedCount = 1;
    ExpectedCount <<= 80;
    EXPECT_EQ(Len80End - Len80Start, ExpectedCount);

    // Jump directly to the middle of length-80 space without seeking!
    const mpz_class Mid = Len80Start + (ExpectedCount / 2) + 123456789;
    const std::string Word = Gen.Generate(Mid);
    EXPECT_EQ(Word.size(), 80u);
    EXPECT_EQ(Gen.Parse(Word), Mid);

    // Also test __uint128_t overload directly.
    const __uint128_t Idx128 = Gen.WordLengthIndex128(70) + (static_cast<__uint128_t>(1) << 68) + 42;
    const std::string Word128 = Gen.Generate(Idx128);
    EXPECT_EQ(Word128.size(), 70u);
    EXPECT_EQ(Gen.Parse128(Word128), Idx128);
}

TEST(MarkovWordGeneratorTest, SpanGenerateOverloads)
{
    TempFile File("markov_test_span.markov");
    WriteFp32Model(File.Path, {
        {'a', 'b', 0.8f},
        {'a', 'c', 0.2f},
        {'b', 'a', 1.0f},
    });

    MarkovWordGenerator Gen(File.Path.string(), "pre_", "_post");
    ASSERT_TRUE(Gen.LoadModel());

    const uint64_t Idx = Gen.WordLengthIndex64(3);
    std::string Buf(16, '\0');
    const size_t Len = Gen.Generate(std::span<char>(Buf), Idx);
    ASSERT_EQ(Len, 3u);
    const std::string Core = Buf.substr(0, Len);
    EXPECT_EQ(Gen.Generate(Idx), "pre_" + Core + "_post");
    EXPECT_EQ(Gen.Parse64(Core), Idx);

    const size_t RevLen = Gen.GenerateReversed(std::span<char>(Buf), Idx);
    ASSERT_EQ(RevLen, 3u);
    EXPECT_EQ(Gen.ParseReversed64(Buf.substr(0, RevLen)), Idx);

    // Buffer too small returns (size_t)-1.
    std::string SmallBuf(2, '\0');
    EXPECT_EQ(Gen.Generate(std::span<char>(SmallBuf), Idx), static_cast<size_t>(-1));
}

TEST(MarkovWordGeneratorTest, Utf8MultibyteCodepoints)
{
    TempFile File("markov_test_utf8.markov");
    // U+00E9 (é), U+20AC (€), U+1F600 (😀)
    WriteFp32Model(File.Path, {
        {0x00E9U, 0x20ACU, 1.0f},
        {0x20ACU, 0x1F600U, 1.0f},
    });

    MarkovWordGenerator Gen(File.Path.string());
    ASSERT_TRUE(Gen.LoadModel());

    const uint64_t Len3Idx = Gen.WordLengthIndex64(3);
    EXPECT_EQ(Gen.Generate(Len3Idx), "\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80");
    EXPECT_EQ(Gen.Parse64("\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80"), Len3Idx);
    EXPECT_EQ(Gen.GenerateReversed(Len3Idx), "\xF0\x9F\x98\x80\xE2\x82\xAC\xC3\xA9");
    EXPECT_EQ(Gen.ParseReversed64("\xF0\x9F\x98\x80\xE2\x82\xAC\xC3\xA9"), Len3Idx);
}

TEST(MarkovWordGeneratorTest, MinMaxLengthAndAffixes)
{
    TempFile File("markov_test_affixes.markov");
    WriteFp32Model(File.Path, {
        {'x', 'x', 1.0f},
    });

    MarkovWordGenerator Gen(File.Path.string(), "pre_", "_post");
    Gen.SetMinLength(3);
    Gen.SetMaxLength(5);

    EXPECT_EQ(Gen.GenerateWord(), "pre_xxx_post");
    EXPECT_EQ(Gen.GenerateWord(), "pre_xxxx_post");
    EXPECT_EQ(Gen.GenerateWord(), "pre_xxxxx_post");
    EXPECT_EQ(Gen.GenerateWord(), "");
}

TEST(MarkovWordGeneratorTest, MinProbabilityFiltersTransitions)
{
    TempFile File("markov_test_min_prob.markov");
    WriteFp32Model(File.Path, {
        {'a', 'b', 0.9f},
        {'a', 'c', 0.1f},
        {'b', 'a', 0.8f},
        {'b', 'c', 0.2f},
        {'z', 'a', 0.05f},
    });

    MarkovWordGenerator Gen(File.Path.string());
    Gen.SetMinProbability(0.5);
    ASSERT_TRUE(Gen.LoadModel());

    // Only a->b (0.9) and b->a (0.8) survive; 'z' has no surviving outgoing transitions.
    EXPECT_EQ(Gen.WordLengthIndex64(2), 2u);
    EXPECT_EQ(Gen.WordLengthIndex64(3), 4u);
    EXPECT_EQ(Gen.Parse("ac"), mpz_class(-1));
    EXPECT_EQ(Gen.Parse("bc"), mpz_class(-1));
    EXPECT_EQ(Gen.Parse("za"), mpz_class(-1));
    EXPECT_GE(Gen.Parse("ab"), mpz_class(2));
    EXPECT_GE(Gen.Parse("ba"), mpz_class(2));

    // Threshold above all transitions causes LoadModel() to fail cleanly.
    Gen.SetMinProbability(0.95);
    EXPECT_FALSE(Gen.LoadModel());
}

TEST(MarkovWordGeneratorTest, CharsetFiltersCharacters)
{
    TempFile File("markov_test_charset.markov");
    WriteFp32Model(File.Path, {
        {'1', '2', 0.8f},
        {'1', 'a', 0.2f},
        {'a', '1', 0.5f},
        {'a', 'b', 0.5f},
        {'b', 'a', 1.0f},
    });

    MarkovWordGenerator Gen(File.Path.string());
    Gen.SetCharset("ab");
    ASSERT_TRUE(Gen.LoadModel());

    // Only a->b and b->a survive (digits are excluded).
    EXPECT_EQ(Gen.WordLengthIndex64(2), 2u);
    EXPECT_EQ(Gen.WordLengthIndex64(3), 4u);
    EXPECT_EQ(Gen.Parse("12"), mpz_class(-1));
    EXPECT_EQ(Gen.Parse("1a"), mpz_class(-1));
    EXPECT_EQ(Gen.Parse("a1"), mpz_class(-1));
    EXPECT_GE(Gen.Parse("ab"), mpz_class(2));
    EXPECT_GE(Gen.Parse("ba"), mpz_class(2));

    // Charset with no matching transitions causes LoadModel() to fail cleanly.
    Gen.SetCharset("xyz");
    EXPECT_FALSE(Gen.LoadModel());
}

TEST(MarkovWordGeneratorTest, HighBudgetExhaustiveEnumeration)
{
    TempFile File("markov_test_high_budget.markov");
    // Construct a model with widely varying stationary start levels and transition levels
    // so Budget - StartLvl and RemBudget - EdgeLvl exceed (RemLen - 1) * MaxLevel.
    WriteFp32Model(File.Path, {
        {'a', 'a', 0.99f},
        {'a', 'b', 0.005f},
        {'a', 'c', 0.005f},
        {'b', 'a', 0.99f},
        {'b', 'b', 0.005f},
        {'b', 'c', 0.005f},
        {'c', 'a', 0.99f},
        {'c', 'b', 0.005f},
        {'c', 'c', 0.005f},
    });

    MarkovWordGenerator Gen(File.Path.string());
    Gen.SetMaxLevel(4);
    ASSERT_TRUE(Gen.LoadModel());

    // Complete 3-char graph: 3 + 9 + 27 = 39 words of length 1..3.
    const uint64_t Total = Gen.WordLengthIndex64(4);
    ASSERT_EQ(Total, 39u);

    std::set<std::string> Seen;
    for (uint64_t i = 0; i < Total; ++i)
    {
        const std::string Word = Gen.Generate(i);
        ASSERT_FALSE(Word.empty()) << "Failed at index " << i;
        EXPECT_TRUE(Seen.insert(Word).second) << "Duplicate word " << Word;
        EXPECT_EQ(Gen.Parse64(Word), i) << "Parse mismatch for " << Word;
    }
    EXPECT_EQ(Seen.size(), 39u);
}

TEST(MarkovWordGeneratorTest, ValidationRejectsCorruptModels)
{
    {
        MarkovWordGenerator Gen("/nonexistent/path/model.markov");
        EXPECT_FALSE(Gen.LoadModel());
        EXPECT_EQ(Gen.Generate(uint64_t(0)), "");
    }

    {
        TempFile File("markov_test_bad_magic.markov");
        WriteFp32Model(File.Path, {{'a', 'b', 1.0f}}, "NOPE");
        MarkovWordGenerator Gen(File.Path.string());
        EXPECT_FALSE(Gen.LoadModel());
    }

    {
        TempFile File("markov_test_bad_version.markov");
        WriteFp32Model(File.Path, {{'a', 'b', 1.0f}}, "PYMK", 2);
        MarkovWordGenerator Gen(File.Path.string());
        EXPECT_FALSE(Gen.LoadModel());
    }

    {
        TempFile File("markov_test_bad_reserved.markov");
        WriteFp32Model(File.Path, {{'a', 'b', 1.0f}}, "PYMK", 1, 0, 1);
        MarkovWordGenerator Gen(File.Path.string());
        EXPECT_FALSE(Gen.LoadModel());
    }

    {
        TempFile File("markov_test_empty.markov");
        WriteFp32Model(File.Path, {});
        MarkovWordGenerator Gen(File.Path.string());
        EXPECT_FALSE(Gen.LoadModel());
    }

    {
        TempFile File("markov_test_unsorted.markov");
        WriteFp32Model(File.Path, {
            {'b', 'a', 1.0f},
            {'a', 'b', 1.0f},
        });
        MarkovWordGenerator Gen(File.Path.string());
        EXPECT_FALSE(Gen.LoadModel());
    }

    {
        TempFile File("markov_test_surrogate.markov");
        WriteFp32Model(File.Path, {
            {0xD800U, 'a', 1.0f},
        });
        MarkovWordGenerator Gen(File.Path.string());
        EXPECT_FALSE(Gen.LoadModel());
    }

    {
        TempFile File("markov_test_bad_prob.markov");
        WriteFp32Model(File.Path, {
            {'a', 'b', 0.0f},
        });
        MarkovWordGenerator Gen(File.Path.string());
        EXPECT_FALSE(Gen.LoadModel());
    }

    {
        TempFile File("markov_test_missing_start.markov");
        WriteFp32Model(File.Path, {{'a', 'b', 1.0f}});
        MarkovWordGenerator Gen(File.Path.string());
        ASSERT_TRUE(Gen.LoadModel());
        EXPECT_EQ(Gen.Parse("z"), mpz_class(-1));
        EXPECT_EQ(Gen.Parse64("z"), static_cast<uint64_t>(-1));
    }
}
