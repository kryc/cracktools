//
//  MarkovWordGenerator.hpp
//  SimdCrack
//
//  Created by Kryc on 23/12/2026.
//  Copyright © 2020 Kryc. All rights reserved.
//

#ifndef MarkovWordGenerator_hpp
#define MarkovWordGenerator_hpp

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <gmpxx.h>

class MarkovWordGenerator
{
public:
    static constexpr uint8_t kDefaultMaxLevel = 15;

    MarkovWordGenerator(void) = default;
    MarkovWordGenerator(std::string_view ModelPath)
        : m_ModelPath(ModelPath) {};
    MarkovWordGenerator(std::string_view ModelPath, std::string_view Prefix, std::string_view Postfix)
        : m_ModelPath(ModelPath), m_Prefix(Prefix), m_Postfix(Postfix) {};

    void SetModelPath(std::string_view ModelPath)
    {
        m_ModelPath = ModelPath;
        m_Loaded = false;
        m_Transitions.clear();
        m_StartChars.clear();
        m_CharToStartIndex.clear();
        ClearDp();
        Reset();
    };
    void SetMinLength(size_t MinLength)
    {
        m_MinLength = MinLength;
        Reset();
    };
    void SetMaxLength(size_t MaxLength)
    {
        m_MaxLength = MaxLength;
        Reset();
    };
    void SetMaxLevel(uint8_t MaxLevel)
    {
        m_MaxLevel = MaxLevel;
        if (m_Loaded)
        {
            RequantizeLevels();
            ClearDp();
            Reset();
        }
    };
    void SetMinProbability(double MinProbability)
    {
        m_MinProbability = MinProbability;
        m_Loaded = false;
        m_Transitions.clear();
        m_StartChars.clear();
        m_CharToStartIndex.clear();
        ClearDp();
        Reset();
    };
    void SetCharset(std::string_view Charset)
    {
        m_Charset = Charset;
        m_Loaded = false;
        m_Transitions.clear();
        m_StartChars.clear();
        m_CharToStartIndex.clear();
        ClearDp();
        Reset();
    };
    void SetPrefix(std::string_view Prefix) { m_Prefix = Prefix; };
    void SetPostfix(std::string_view Postfix) { m_Postfix = Postfix; };
    const std::string_view GetModelPath(void) const { return m_ModelPath; };

    bool LoadModel(void);
    bool IsLoaded(void) const { return m_Loaded; };
    void Reset(void);

    // Sequential probability-ordered word generation (respects MinLength/MaxLength).
    std::string GenerateWord(void);

    // Random-access word generation matching WordGenerator's interface.
    const std::string Generate(const uint64_t Value);
    const std::string GenerateReversed(const uint64_t Value);
    const std::string Generate(const __uint128_t Value);
    const std::string GenerateReversed(const __uint128_t Value);
    const std::string Generate(const mpz_class& Value);
    const std::string GenerateReversed(const mpz_class& Value);
    const size_t Generate(std::span<char> Destination, const mpz_class& Value);
    const size_t GenerateReversed(std::span<char> Destination, const mpz_class& Value);
    const size_t Generate(std::span<char> Destination, const __uint128_t Value);
    const size_t GenerateReversed(std::span<char> Destination, const __uint128_t Value);
    const size_t Generate(std::span<char> Destination, const uint64_t Value);
    const size_t GenerateReversed(std::span<char> Destination, const uint64_t Value);

    // Inverse mapping (word -> index) matching WordGenerator's interface.
    const mpz_class Parse(std::string_view Word) const;
    const mpz_class ParseReversed(std::string_view Word) const;
    const __uint128_t Parse128(std::string_view Word) const;
    const __uint128_t ParseReversed128(std::string_view Word) const;
    const uint64_t Parse64(std::string_view Word) const;
    const uint64_t ParseReversed64(std::string_view Word) const;

    // Starting index for words of a given length, matching WordGenerator's interface.
    void WordLengthIndex(const size_t WordLength, uint64_t& Index) const;
    void WordLengthIndex(const size_t WordLength, __uint128_t& Index) const;
    void WordLengthIndex(const size_t WordLength, mpz_class& Index) const;
    const mpz_class WordLengthIndex(const size_t WordLength) const;
    const uint64_t WordLengthIndex64(const size_t WordLength) const;
    const __uint128_t WordLengthIndex128(const size_t WordLength) const;

private:
    static constexpr size_t kNoStartIndex = static_cast<size_t>(-1);

    struct StartChar
    {
        uint32_t Char = 0;
        double Prob = 0.0;
        uint8_t Level = 0;
    };

    struct Transition
    {
        uint32_t Char = 0;
        size_t TargetStartIndex = kNoStartIndex;
        double Prob = 0.0;
        uint8_t Level = 0;
    };

    void ComputeStartProbabilities(void);
    void RequantizeLevels(void);
    void ClearDp(void) const;
    void EnsureLength(size_t Length) const;
    std::optional<std::vector<uint32_t>> UnrankCodepoints(const mpz_class& Value) const;
    const size_t WriteCodepoints(std::span<char> Destination, const std::vector<uint32_t>& Codepoints, bool Reverse) const;
    std::string FormatWord(const std::vector<uint32_t>& Codepoints, bool Reverse) const;

    std::string m_ModelPath;
    size_t m_MinLength = 0;
    size_t m_MaxLength = 0;
    uint8_t m_MaxLevel = kDefaultMaxLevel;
    double m_MinProbability = 0.0;
    std::string m_Charset;
    std::string m_Prefix;
    std::string m_Postfix;
    bool m_Loaded = false;

    std::vector<StartChar> m_StartChars;
    std::unordered_map<uint32_t, size_t> m_CharToStartIndex;
    std::vector<std::vector<Transition>> m_Transitions;

    // Lazy DP tables for O(L * |edges|) unranking and ranking.
    // m_Dp[len][u][b] = number of length-`len` suffixes starting at start-char `u` with remaining level `b` (for len >= 2).
    mutable std::vector<std::vector<std::vector<mpz_class>>> m_Dp;
    // m_LengthLevelCounts[len][b] = number of length-`len` words with total level `b`.
    mutable std::vector<std::vector<mpz_class>> m_LengthLevelCounts;
    // m_LengthPrefixSums[k] = total number of words of length 1..k (so WordLengthIndex(L) = m_LengthPrefixSums[L - 1]).
    mutable std::vector<mpz_class> m_LengthPrefixSums;
    mutable bool m_ExhaustedLength = false;

    // Sequential iteration state for GenerateWord().
    bool m_SeqInitialized = false;
    mpz_class m_NextIndex = 0;
    mpz_class m_EndIndex = 0;
    bool m_HasEndIndex = false;
};

#endif /* MarkovWordGenerator_hpp */