//
//  AffixWordGenerator.hpp
//  SimdCrack
//
//  Created by Kryc on 23/12/2026.
//  Copyright © 2026 Kryc. All rights reserved.
//

#ifndef AffixWordGenerator_hpp
#define AffixWordGenerator_hpp

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gmpxx.h>

#include "Util.hpp"

template <typename GeneratorT>
class AffixWordGenerator
{
public:
    AffixWordGenerator(void) = default;

    explicit AffixWordGenerator(GeneratorT Generator)
        : m_Generator(std::move(Generator)) {};

    AffixWordGenerator(GeneratorT Generator, std::string_view Prefix, std::string_view Postfix)
        : m_Generator(std::move(Generator))
    {
        if (!Prefix.empty())
        {
            m_Prefixes.emplace_back(Prefix);
        }
        if (!Postfix.empty())
        {
            m_Postfixes.emplace_back(Postfix);
        }
    }

    AffixWordGenerator(GeneratorT Generator, std::vector<std::string> Prefixes, std::vector<std::string> Postfixes)
        : m_Generator(std::move(Generator)),
          m_Prefixes(std::move(Prefixes)),
          m_Postfixes(std::move(Postfixes)) {};

    GeneratorT& Generator(void) { return m_Generator; };
    const GeneratorT& Generator(void) const { return m_Generator; };

    void SetPrefix(std::string_view Prefix)
    {
        m_Prefixes.clear();
        if (!Prefix.empty())
        {
            m_Prefixes.emplace_back(Prefix);
        }
        Reset();
    }

    void SetPostfix(std::string_view Postfix)
    {
        m_Postfixes.clear();
        if (!Postfix.empty())
        {
            m_Postfixes.emplace_back(Postfix);
        }
        Reset();
    }

    void AddPrefix(std::string_view Prefix)
    {
        m_Prefixes.emplace_back(Prefix);
        Reset();
    }

    void AddPostfix(std::string_view Postfix)
    {
        m_Postfixes.emplace_back(Postfix);
        Reset();
    }

    static bool LoadAffixFile(const std::filesystem::path& FilePath, std::vector<std::string>& Destination)
    {
        std::ifstream File(FilePath);
        if (!File.is_open())
        {
            std::cerr << "Unable to open affix file: " << FilePath << std::endl;
            return false;
        }

        std::string Line;
        while (std::getline(File, Line))
        {
            if (!Line.empty() && Line.back() == '\r')
            {
                Line.pop_back();
            }
            Destination.push_back(std::move(Line));
        }

        return true;
    }

    static bool AppendAffixOrFile(std::string_view Value, std::vector<std::string>& Destination)
    {
        std::error_code ErrorCode;
        const std::filesystem::path Candidate(Value);
        if (!Value.empty() && std::filesystem::is_regular_file(Candidate, ErrorCode) && !ErrorCode)
        {
            return LoadAffixFile(Candidate, Destination);
        }
        Destination.emplace_back(Value);
        return true;
    }

    bool AddPrefixFile(const std::filesystem::path& FilePath)
    {
        if (!LoadAffixFile(FilePath, m_Prefixes))
        {
            return false;
        }
        Reset();
        return true;
    }

    bool AddPostfixFile(const std::filesystem::path& FilePath)
    {
        if (!LoadAffixFile(FilePath, m_Postfixes))
        {
            return false;
        }
        Reset();
        return true;
    }

    bool AddPrefixOrFile(std::string_view Value)
    {
        if (!AppendAffixOrFile(Value, m_Prefixes))
        {
            return false;
        }
        Reset();
        return true;
    }

    bool AddPostfixOrFile(std::string_view Value)
    {
        if (!AppendAffixOrFile(Value, m_Postfixes))
        {
            return false;
        }
        Reset();
        return true;
    }

    void SetPrefixes(std::vector<std::string> Prefixes)
    {
        m_Prefixes = std::move(Prefixes);
        Reset();
    }

    void SetPostfixes(std::vector<std::string> Postfixes)
    {
        m_Postfixes = std::move(Postfixes);
        Reset();
    }

    void ClearPrefixes(void)
    {
        m_Prefixes.clear();
        Reset();
    }

    void ClearPostfixes(void)
    {
        m_Postfixes.clear();
        Reset();
    }

    const std::vector<std::string>& GetPrefixes(void) const { return m_Prefixes; };
    const std::vector<std::string>& GetPostfixes(void) const { return m_Postfixes; };

    size_t GetPrefixCount(void) const { return m_Prefixes.empty() ? 1 : m_Prefixes.size(); };
    size_t GetPostfixCount(void) const { return m_Postfixes.empty() ? 1 : m_Postfixes.size(); };
    size_t GetAffixCount(void) const { return GetPrefixCount() * GetPostfixCount(); };

    void SetMinLength(size_t MinLength)
    {
        m_MinLength = MinLength;
        Reset();
    }

    void SetMaxLength(size_t MaxLength)
    {
        m_MaxLength = MaxLength;
        Reset();
    }

    void Reset(void)
    {
        m_SeqInitialized = false;
        m_NextIndex = 0;
        m_EndIndex = 0;
        m_HasEndIndex = false;
    }

    std::string GenerateWord(void)
    {
        if (!m_SeqInitialized)
        {
            size_t MinLen = m_MinLength;
            size_t MaxLen = m_MaxLength;

            if (MinLen == 0 && MaxLen == 0)
            {
                m_NextIndex = 0;
                m_HasEndIndex = false;
            }
            else
            {
                if (MaxLen == 0)
                {
                    MaxLen = MinLen;
                }
                else if (MinLen == 0)
                {
                    MinLen = 1;
                }
                else if (MinLen > MaxLen)
                {
                    std::cerr << "AffixWordGenerator min length exceeds max length." << std::endl;
                    return "";
                }

                m_NextIndex = WordLengthIndex(MinLen);
                m_EndIndex = WordLengthIndex(MaxLen + 1);
                m_HasEndIndex = true;
            }
            m_SeqInitialized = true;
        }

        if (m_HasEndIndex && m_NextIndex >= m_EndIndex)
        {
            return "";
        }

        std::string Word = Generate(m_NextIndex);
        if (Word.empty())
        {
            return "";
        }

        m_NextIndex += 1;
        return Word;
    }

    const std::string Generate(const uint64_t Value)
    {
        const size_t K = GetAffixCount();
        const uint64_t BaseIndex = Value / K;
        const size_t AffixIdx = static_cast<size_t>(Value % K);
        return ApplyAffixes(m_Generator.Generate(BaseIndex), AffixIdx);
    }

    const std::string GenerateReversed(const uint64_t Value)
    {
        const size_t K = GetAffixCount();
        const uint64_t BaseIndex = Value / K;
        const size_t AffixIdx = static_cast<size_t>(Value % K);
        return ApplyAffixes(m_Generator.GenerateReversed(BaseIndex), AffixIdx);
    }

    const std::string Generate(const __uint128_t Value)
    {
        const size_t K = GetAffixCount();
        const __uint128_t BaseIndex = Value / K;
        const size_t AffixIdx = static_cast<size_t>(Value % K);
        return ApplyAffixes(m_Generator.Generate(BaseIndex), AffixIdx);
    }

    const std::string GenerateReversed(const __uint128_t Value)
    {
        const size_t K = GetAffixCount();
        const __uint128_t BaseIndex = Value / K;
        const size_t AffixIdx = static_cast<size_t>(Value % K);
        return ApplyAffixes(m_Generator.GenerateReversed(BaseIndex), AffixIdx);
    }

    const std::string Generate(const mpz_class& Value)
    {
        if (Value < 0)
        {
            return "";
        }
        const size_t K = GetAffixCount();
        mpz_class BaseIndex;
        mpz_class Rem;
        mpz_fdiv_qr_ui(BaseIndex.get_mpz_t(), Rem.get_mpz_t(), Value.get_mpz_t(), K);
        return ApplyAffixes(m_Generator.Generate(BaseIndex), static_cast<size_t>(Rem.get_ui()));
    }

    const std::string GenerateReversed(const mpz_class& Value)
    {
        if (Value < 0)
        {
            return "";
        }
        const size_t K = GetAffixCount();
        mpz_class BaseIndex;
        mpz_class Rem;
        mpz_fdiv_qr_ui(BaseIndex.get_mpz_t(), Rem.get_mpz_t(), Value.get_mpz_t(), K);
        return ApplyAffixes(m_Generator.GenerateReversed(BaseIndex), static_cast<size_t>(Rem.get_ui()));
    }

    const size_t Generate(std::span<char> Destination, const mpz_class& Value)
    {
        if (Value < 0)
        {
            return static_cast<size_t>(-1);
        }
        const size_t K = GetAffixCount();
        mpz_class BaseIndex;
        mpz_class Rem;
        mpz_fdiv_qr_ui(BaseIndex.get_mpz_t(), Rem.get_mpz_t(), Value.get_mpz_t(), K);
        return WriteWithAffixes(Destination, static_cast<size_t>(Rem.get_ui()),
            [&](std::span<char> CoreDest) { return m_Generator.Generate(CoreDest, BaseIndex); });
    }

    const size_t GenerateReversed(std::span<char> Destination, const mpz_class& Value)
    {
        if (Value < 0)
        {
            return static_cast<size_t>(-1);
        }
        const size_t K = GetAffixCount();
        mpz_class BaseIndex;
        mpz_class Rem;
        mpz_fdiv_qr_ui(BaseIndex.get_mpz_t(), Rem.get_mpz_t(), Value.get_mpz_t(), K);
        return WriteStringWithAffixes(Destination, m_Generator.GenerateReversed(BaseIndex), static_cast<size_t>(Rem.get_ui()));
    }

    const size_t Generate(std::span<char> Destination, const __uint128_t Value)
    {
        const size_t K = GetAffixCount();
        const __uint128_t BaseIndex = Value / K;
        const size_t AffixIdx = static_cast<size_t>(Value % K);
        return WriteWithAffixes(Destination, AffixIdx,
            [&](std::span<char> CoreDest) { return m_Generator.Generate(CoreDest, BaseIndex); });
    }

    const size_t GenerateReversed(std::span<char> Destination, const __uint128_t Value)
    {
        const size_t K = GetAffixCount();
        const __uint128_t BaseIndex = Value / K;
        const size_t AffixIdx = static_cast<size_t>(Value % K);
        return WriteStringWithAffixes(Destination, m_Generator.GenerateReversed(BaseIndex), AffixIdx);
    }

    const size_t Generate(std::span<char> Destination, const uint64_t Value)
    {
        const size_t K = GetAffixCount();
        const uint64_t BaseIndex = Value / K;
        const size_t AffixIdx = static_cast<size_t>(Value % K);
        return WriteWithAffixes(Destination, AffixIdx,
            [&](std::span<char> CoreDest) { return m_Generator.Generate(CoreDest, BaseIndex); });
    }

    const size_t GenerateReversed(std::span<char> Destination, const uint64_t Value)
    {
        const size_t K = GetAffixCount();
        const uint64_t BaseIndex = Value / K;
        const size_t AffixIdx = static_cast<size_t>(Value % K);
        return WriteStringWithAffixes(Destination, m_Generator.GenerateReversed(BaseIndex), AffixIdx);
    }

    const mpz_class Parse(std::string_view Word) const
    {
        return ParseInternal(Word, false);
    }

    const mpz_class ParseReversed(std::string_view Word) const
    {
        return ParseInternal(Word, true);
    }

    const __uint128_t Parse128(std::string_view Word) const
    {
        return Util::MpzToUint128(Parse(Word));
    }

    const __uint128_t ParseReversed128(std::string_view Word) const
    {
        return Util::MpzToUint128(ParseReversed(Word));
    }

    const uint64_t Parse64(std::string_view Word) const
    {
        return Util::MpzToUint64(Parse(Word));
    }

    const uint64_t ParseReversed64(std::string_view Word) const
    {
        return Util::MpzToUint64(ParseReversed(Word));
    }

    void WordLengthIndex(const size_t WordLength, uint64_t& Index) const
    {
        Index = WordLengthIndex64(WordLength);
    }

    void WordLengthIndex(const size_t WordLength, __uint128_t& Index) const
    {
        Index = WordLengthIndex128(WordLength);
    }

    void WordLengthIndex(const size_t WordLength, mpz_class& Index) const
    {
        Index = WordLengthIndex(WordLength);
    }

    const mpz_class WordLengthIndex(const size_t WordLength) const
    {
        return m_Generator.WordLengthIndex(WordLength) * Util::ToMpz(static_cast<uint64_t>(GetAffixCount()));
    }

    const uint64_t WordLengthIndex64(const size_t WordLength) const
    {
        return Util::MpzToUint64(WordLengthIndex(WordLength));
    }

    const __uint128_t WordLengthIndex128(const size_t WordLength) const
    {
        return Util::MpzToUint128(WordLengthIndex(WordLength));
    }

private:
    std::string_view PrefixAt(size_t Index) const
    {
        return m_Prefixes.empty() ? std::string_view{} : std::string_view(m_Prefixes[Index]);
    }

    std::string_view PostfixAt(size_t Index) const
    {
        return m_Postfixes.empty() ? std::string_view{} : std::string_view(m_Postfixes[Index]);
    }

    std::string ApplyAffixes(const std::string& Core, size_t AffixIdx) const
    {
        if (Core.empty())
        {
            return "";
        }
        const size_t S = GetPostfixCount();
        const std::string_view Prefix = PrefixAt(AffixIdx / S);
        const std::string_view Postfix = PostfixAt(AffixIdx % S);

        std::string Result;
        Result.reserve(Prefix.size() + Core.size() + Postfix.size());
        Result.append(Prefix);
        Result.append(Core);
        Result.append(Postfix);
        return Result;
    }

    template <typename CoreFn>
    const size_t WriteWithAffixes(std::span<char> Destination, size_t AffixIdx, CoreFn&& GenerateCore) const
    {
        const size_t S = GetPostfixCount();
        const std::string_view Prefix = PrefixAt(AffixIdx / S);
        const std::string_view Postfix = PostfixAt(AffixIdx % S);

        if (Prefix.size() + Postfix.size() > Destination.size())
        {
            return static_cast<size_t>(-1);
        }

        const size_t MaxCoreSize = Destination.size() - Prefix.size() - Postfix.size();
        const size_t CoreLen = GenerateCore(Destination.subspan(Prefix.size(), MaxCoreSize));
        if (CoreLen == static_cast<size_t>(-1) || CoreLen > MaxCoreSize)
        {
            return static_cast<size_t>(-1);
        }

        if (!Prefix.empty())
        {
            std::copy(Prefix.begin(), Prefix.end(), Destination.begin());
        }
        if (!Postfix.empty())
        {
            std::copy(Postfix.begin(), Postfix.end(), Destination.subspan(Prefix.size() + CoreLen).begin());
        }

        return Prefix.size() + CoreLen + Postfix.size();
    }

    const size_t WriteStringWithAffixes(std::span<char> Destination, const std::string& Core, size_t AffixIdx) const
    {
        if (Core.empty())
        {
            return static_cast<size_t>(-1);
        }
        const size_t S = GetPostfixCount();
        const std::string_view Prefix = PrefixAt(AffixIdx / S);
        const std::string_view Postfix = PostfixAt(AffixIdx % S);
        const size_t TotalLen = Prefix.size() + Core.size() + Postfix.size();
        if (TotalLen > Destination.size())
        {
            return static_cast<size_t>(-1);
        }
        if (!Prefix.empty())
        {
            std::copy(Prefix.begin(), Prefix.end(), Destination.begin());
        }
        std::copy(Core.begin(), Core.end(), Destination.subspan(Prefix.size()).begin());
        if (!Postfix.empty())
        {
            std::copy(Postfix.begin(), Postfix.end(), Destination.subspan(Prefix.size() + Core.size()).begin());
        }
        return TotalLen;
    }

    bool IsValidCore(std::string_view Core) const
    {
        if (Core.empty())
        {
            return false;
        }
        if constexpr (requires { m_Generator.GetCharset(); })
        {
            const std::string_view Charset = m_Generator.GetCharset();
            for (const char C : Core)
            {
                if (Charset.find(C) == std::string_view::npos)
                {
                    return false;
                }
            }
        }
        return true;
    }

    const mpz_class ParseInternal(std::string_view Word, bool Reverse) const
    {
        const size_t P = GetPrefixCount();
        const size_t S = GetPostfixCount();
        const size_t K = P * S;

        struct Candidate
        {
            size_t PrefixIdx;
            size_t PostfixIdx;
            size_t AffixLen;
        };

        std::vector<Candidate> Matches;
        for (size_t p = 0; p < P; ++p)
        {
            const std::string_view Prefix = PrefixAt(p);
            if (!Word.starts_with(Prefix))
            {
                continue;
            }
            for (size_t s = 0; s < S; ++s)
            {
                const std::string_view Postfix = PostfixAt(s);
                if (Prefix.size() + Postfix.size() >= Word.size())
                {
                    continue;
                }
                if (!Word.ends_with(Postfix))
                {
                    continue;
                }
                Matches.push_back(Candidate{p, s, Prefix.size() + Postfix.size()});
            }
        }

        // Prefer longest matching affix pair so specific affixes beat empty/shorter ones.
        std::stable_sort(Matches.begin(), Matches.end(), [](const Candidate& A, const Candidate& B) {
            return A.AffixLen > B.AffixLen;
        });

        for (const auto& Match : Matches)
        {
            const std::string_view Prefix = PrefixAt(Match.PrefixIdx);
            const std::string_view Postfix = PostfixAt(Match.PostfixIdx);
            const std::string_view Core = Word.substr(Prefix.size(), Word.size() - Prefix.size() - Postfix.size());
            if (!IsValidCore(Core))
            {
                continue;
            }

            const mpz_class BaseIndex = Reverse ? m_Generator.ParseReversed(Core) : m_Generator.Parse(Core);
            if (BaseIndex < 0)
            {
                continue;
            }

            const size_t AffixIdx = Match.PrefixIdx * S + Match.PostfixIdx;
            return BaseIndex * Util::ToMpz(static_cast<uint64_t>(K)) + Util::ToMpz(static_cast<uint64_t>(AffixIdx));
        }

        return mpz_class(-1);
    }

    GeneratorT m_Generator;
    std::vector<std::string> m_Prefixes;
    std::vector<std::string> m_Postfixes;
    size_t m_MinLength = 0;
    size_t m_MaxLength = 0;
    bool m_SeqInitialized = false;
    mpz_class m_NextIndex = 0;
    mpz_class m_EndIndex = 0;
    bool m_HasEndIndex = false;
};

#endif /* AffixWordGenerator_hpp */
