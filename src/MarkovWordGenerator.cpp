//
//  MarkovWordGenerator.cpp
//  SimdCrack
//
//  Created by Kryc on 23/12/2026.
//  Copyright © 2020 Kryc. All rights reserved.
//

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>

#include "MarkovWordGenerator.hpp"
#include "UnsafeBuffer.hpp"
#include "Util.hpp"

namespace {

constexpr std::array<uint8_t, 4> kMagic = {'P', 'Y', 'M', 'K'};
constexpr uint8_t kVersion = 1;
constexpr uint8_t kFlagFp32 = 0;
constexpr uint8_t kFlagFp16 = 1;
constexpr size_t kHeaderSize = 16;
constexpr size_t kFp32RecordSize = 12;
constexpr size_t kFp16RecordSize = 10;

uint8_t
QuantizeLevel(
    double Prob,
    uint8_t MaxLevel
)
{
    if (Prob <= 0.0)
    {
        return MaxLevel;
    }
    const double NegLog2 = -std::log2(std::clamp(Prob, 1e-300, 1.0));
    const long long Rounded = std::llround(NegLog2);
    if (Rounded <= 0)
    {
        return 0;
    }
    if (Rounded >= static_cast<long long>(MaxLevel))
    {
        return MaxLevel;
    }
    return static_cast<uint8_t>(Rounded);
}

} // namespace

bool
MarkovWordGenerator::LoadModel(
    void
)
{
    m_Loaded = false;
    m_Transitions.clear();
    m_StartChars.clear();
    m_CharToStartIndex.clear();
    ClearDp();
    Reset();

    if (m_ModelPath.empty())
    {
        std::cerr << "Markov model path is not set." << std::endl;
        return false;
    }

    // Check the file exists and is large enough to contain the header.
    std::error_code ErrorCode;
    const auto FileSize = std::filesystem::file_size(m_ModelPath, ErrorCode);
    if (ErrorCode)
    {
        std::cerr << "Unable to stat Markov model file: " << m_ModelPath << std::endl;
        return false;
    }
    if (FileSize < kHeaderSize)
    {
        std::cerr << "Markov model file is too small to contain a valid model." << std::endl;
        return false;
    }

    // Open the model file and read the header.
    std::ifstream ModelFile(m_ModelPath, std::ios::binary);
    if (!ModelFile.is_open())
    {
        std::cerr << "Unable to open Markov model file: " << m_ModelPath << std::endl;
        return false;
    }

    std::array<uint8_t, kHeaderSize> HeaderBytes{};
    ModelFile.read(reinterpret_cast<char*>(HeaderBytes.data()), static_cast<std::streamsize>(HeaderBytes.size()));
    if (!ModelFile)
    {
        std::cerr << "Truncated Markov model header: " << m_ModelPath << std::endl;
        return false;
    }

    const std::span<const uint8_t, kHeaderSize> HeaderSpan(HeaderBytes);
    if (!std::equal(kMagic.begin(), kMagic.end(), HeaderSpan.begin()))
    {
        std::cerr << "Invalid Markov model file: " << m_ModelPath << std::endl;
        return false;
    }

    const uint8_t Version = HeaderSpan[4];
    if (Version != kVersion)
    {
        std::cerr << "Unsupported Markov model version: " << static_cast<int>(Version) << std::endl;
        return false;
    }

    const uint8_t Flags = HeaderSpan[5];
    const uint16_t Reserved = cracktools::LoadTypeLittleEndian<uint16_t>(HeaderSpan.subspan<6, 2>());
    if ((Flags != kFlagFp32 && Flags != kFlagFp16) || Reserved != 0)
    {
        std::cerr << "Unsupported Markov model flags or nonzero reserved field." << std::endl;
        return false;
    }

    const uint64_t TransitionCount = cracktools::LoadTypeLittleEndian<uint64_t>(HeaderSpan.subspan<8, 8>());
    if (TransitionCount == 0)
    {
        std::cerr << "Markov model has no transitions." << std::endl;
        return false;
    }

    const size_t RecordSize = (Flags == kFlagFp16) ? kFp16RecordSize : kFp32RecordSize;
    const uint64_t PayloadSize = FileSize - kHeaderSize;
    if ((PayloadSize % RecordSize) != 0 || (PayloadSize / RecordSize) != TransitionCount)
    {
        std::cerr << "Markov model file size does not match expected size based on transition count." << std::endl;
        return false;
    }

    // Prepare optional charset filter.
    std::unordered_set<uint32_t> AllowedChars;
    if (!m_Charset.empty())
    {
        const auto DecodedCharset = Util::DecodeUTF8(m_Charset);
        if (!DecodedCharset.has_value())
        {
            std::cerr << "Invalid UTF-8 in Markov charset filter." << std::endl;
            return false;
        }
        AllowedChars.reserve(DecodedCharset->size());
        for (const uint32_t Cp : *DecodedCharset)
        {
            AllowedChars.insert(Cp);
        }
    }

    // Read and validate all transitions.
    bool HasPrevious = false;
    uint32_t PrevSource = 0;
    uint32_t PrevDest = 0;

    std::unordered_map<uint32_t, std::vector<Transition>> RawTransitions;
    std::array<uint8_t, kFp32RecordSize> RecordBytes{};
    for (uint64_t i = 0; i < TransitionCount; ++i)
    {
        ModelFile.read(reinterpret_cast<char*>(RecordBytes.data()), static_cast<std::streamsize>(RecordSize));
        if (!ModelFile)
        {
            std::cerr << "Truncated Markov model file." << std::endl;
            m_StartChars.clear();
            return false;
        }

        const std::span<const uint8_t, kFp32RecordSize> RecordSpan(RecordBytes);
        const uint32_t Source = cracktools::LoadTypeLittleEndian<uint32_t>(RecordSpan.subspan<0, 4>());
        const uint32_t Dest = cracktools::LoadTypeLittleEndian<uint32_t>(RecordSpan.subspan<4, 4>());
        const float Probability = (Flags == kFlagFp16)
            ? Util::HalfToFloat(cracktools::LoadTypeLittleEndian<uint16_t>(RecordSpan.subspan<8, 2>()))
            : std::bit_cast<float>(cracktools::LoadTypeLittleEndian<uint32_t>(RecordSpan.subspan<8, 4>()));

        if (!Util::IsValidUnicodeScalar(Source) || !Util::IsValidUnicodeScalar(Dest))
        {
            std::cerr << "Markov model contains an invalid Unicode scalar value." << std::endl;
            m_StartChars.clear();
            return false;
        }

        if (HasPrevious && (Source < PrevSource || (Source == PrevSource && Dest <= PrevDest)))
        {
            std::cerr << "Markov model transitions must be strictly sorted and unique." << std::endl;
            m_StartChars.clear();
            return false;
        }

        if (!std::isfinite(Probability) || Probability <= 0.0f || Probability > 1.0f)
        {
            std::cerr << "Markov model probabilities must be finite and in (0, 1]." << std::endl;
            m_StartChars.clear();
            return false;
        }

        const bool PassesProb = static_cast<double>(Probability) >= m_MinProbability;
        const bool PassesCharset = AllowedChars.empty() ||
            (AllowedChars.contains(Source) && AllowedChars.contains(Dest));
        if (PassesProb && PassesCharset)
        {
            auto& Row = RawTransitions[Source];
            if (Row.empty())
            {
                m_StartChars.push_back(StartChar{Source, 0.0, 0});
            }
            Row.push_back(Transition{Dest, kNoStartIndex, static_cast<double>(Probability), 0});
        }

        HasPrevious = true;
        PrevSource = Source;
        PrevDest = Dest;
    }

    if (m_StartChars.empty())
    {
        std::cerr << "Markov model has no transitions matching the configured filters." << std::endl;
        return false;
    }

    // Build initial indexed transitions so ComputeStartProbabilities can run on them.
    m_Transitions.resize(m_StartChars.size());
    for (size_t i = 0; i < m_StartChars.size(); ++i)
    {
        m_CharToStartIndex.emplace(m_StartChars[i].Char, i);
        m_Transitions[i] = std::move(RawTransitions[m_StartChars[i].Char]);
    }

    // Compute stationary start probabilities and sort m_StartChars in descending probability order.
    ComputeStartProbabilities();

    // Reorder m_Transitions and rebuild m_CharToStartIndex to match sorted m_StartChars.
    std::vector<std::vector<Transition>> SortedTransitions(m_StartChars.size());
    for (size_t NewIdx = 0; NewIdx < m_StartChars.size(); ++NewIdx)
    {
        const size_t OldIdx = m_CharToStartIndex[m_StartChars[NewIdx].Char];
        SortedTransitions[NewIdx] = std::move(m_Transitions[OldIdx]);
    }
    m_Transitions = std::move(SortedTransitions);

    m_CharToStartIndex.clear();
    m_CharToStartIndex.reserve(m_StartChars.size());
    for (size_t i = 0; i < m_StartChars.size(); ++i)
    {
        m_CharToStartIndex.emplace(m_StartChars[i].Char, i);
    }

    // Sort each transition row by descending probability (tie-break by codepoint) and resolve target indices.
    for (auto& Row : m_Transitions)
    {
        std::sort(Row.begin(), Row.end(), [](const Transition& A, const Transition& B) {
            if (A.Prob != B.Prob)
            {
                return A.Prob > B.Prob;
            }
            return A.Char < B.Char;
        });

        for (auto& Edge : Row)
        {
            const auto TargetIt = m_CharToStartIndex.find(Edge.Char);
            Edge.TargetStartIndex = (TargetIt != m_CharToStartIndex.end()) ? TargetIt->second : kNoStartIndex;
        }
    }

    RequantizeLevels();
    m_Loaded = true;
    return true;
}

void
MarkovWordGenerator::ComputeStartProbabilities(
    void
)
{
    const size_t Count = m_StartChars.size();
    if (Count == 0)
    {
        return;
    }

    struct IndexedEdge
    {
        size_t TargetIndex;
        double Prob;
    };
    std::vector<std::vector<IndexedEdge>> OutEdges(Count);
    std::vector<double> DanglingProb(Count, 0.0);

    for (size_t i = 0; i < Count; ++i)
    {
        const auto& Row = m_Transitions[i];
        double RowSum = 0.0;
        for (const auto& Edge : Row)
        {
            RowSum += Edge.Prob;
        }
        if (RowSum <= 0.0)
        {
            DanglingProb[i] = 1.0;
            continue;
        }

        for (const auto& Edge : Row)
        {
            const double Prob = Edge.Prob / RowSum;
            const auto TargetIt = m_CharToStartIndex.find(Edge.Char);
            if (TargetIt != m_CharToStartIndex.end())
            {
                OutEdges[i].push_back(IndexedEdge{TargetIt->second, Prob});
            }
            else
            {
                DanglingProb[i] += Prob;
            }
        }
    }

    // Estimate the stationary distribution via damped power iteration (PageRank).
    constexpr double kDamping = 0.85;
    constexpr int kIterations = 20;
    const double InvCount = 1.0 / static_cast<double>(Count);

    std::vector<double> Rank(Count, InvCount);
    std::vector<double> NextRank(Count, 0.0);

    for (int Iter = 0; Iter < kIterations; ++Iter)
    {
        double DanglingSum = 0.0;
        for (size_t i = 0; i < Count; ++i)
        {
            DanglingSum += Rank[i] * DanglingProb[i];
        }

        const double Base = (1.0 - kDamping) * InvCount + kDamping * DanglingSum * InvCount;
        std::fill(NextRank.begin(), NextRank.end(), Base);

        for (size_t i = 0; i < Count; ++i)
        {
            const double Contrib = kDamping * Rank[i];
            for (const auto& Edge : OutEdges[i])
            {
                NextRank[Edge.TargetIndex] += Contrib * Edge.Prob;
            }
        }

        Rank.swap(NextRank);
    }

    double TotalRank = 0.0;
    for (double R : Rank)
    {
        TotalRank += R;
    }

    for (size_t i = 0; i < Count; ++i)
    {
        m_StartChars[i].Prob = (TotalRank > 0.0) ? (Rank[i] / TotalRank) : InvCount;
    }

    std::sort(m_StartChars.begin(), m_StartChars.end(), [](const StartChar& A, const StartChar& B) {
        if (A.Prob != B.Prob)
        {
            return A.Prob > B.Prob;
        }
        return A.Char < B.Char;
    });
}

void
MarkovWordGenerator::RequantizeLevels(
    void
)
{
    for (auto& Sc : m_StartChars)
    {
        Sc.Level = QuantizeLevel(Sc.Prob, m_MaxLevel);
    }
    for (auto& Row : m_Transitions)
    {
        for (auto& Edge : Row)
        {
            Edge.Level = QuantizeLevel(Edge.Prob, m_MaxLevel);
        }
    }
}

void
MarkovWordGenerator::ClearDp(
    void
) const
{
    m_Dp.clear();
    m_LengthLevelCounts.clear();
    m_LengthPrefixSums.clear();
    m_ExhaustedLength = false;
}

void
MarkovWordGenerator::EnsureLength(
    size_t Length
) const
{
    if (!m_Loaded || m_StartChars.empty())
    {
        return;
    }

    const size_t NumStart = m_StartChars.size();
    const size_t MaxLevel = static_cast<size_t>(m_MaxLevel);

    if (m_LengthPrefixSums.empty())
    {
        // Index 0 = prefix sum for length 0 (0 words).
        m_LengthPrefixSums.emplace_back(0);
        m_LengthLevelCounts.emplace_back();
        m_Dp.emplace_back();
    }

    while (m_LengthPrefixSums.size() <= Length && !m_ExhaustedLength)
    {
        const size_t CurLen = m_LengthPrefixSums.size();
        const size_t MaxTotalBudget = CurLen * MaxLevel;

        if (CurLen == 1)
        {
            m_Dp.emplace_back(); // Length 1 uses implicit base case Count[1][c][0] = 1.
            std::vector<mpz_class> LevelCounts(MaxTotalBudget + 1, mpz_class(0));
            for (const auto& Sc : m_StartChars)
            {
                LevelCounts[Sc.Level] += 1;
            }
            const mpz_class LengthTotal = Util::ToMpz(static_cast<uint64_t>(NumStart));
            m_LengthLevelCounts.push_back(std::move(LevelCounts));
            m_LengthPrefixSums.push_back(m_LengthPrefixSums.back() + LengthTotal);
            continue;
        }

        const size_t SuffixMaxBudget = (CurLen - 1) * MaxLevel;
        std::vector<std::vector<mpz_class>> CurDp(NumStart, std::vector<mpz_class>(SuffixMaxBudget + 1, mpz_class(0)));

        if (CurLen == 2)
        {
            for (size_t u = 0; u < NumStart; ++u)
            {
                for (const auto& Edge : m_Transitions[u])
                {
                    CurDp[u][Edge.Level] += 1;
                }
            }
        }
        else
        {
            const auto& PrevDp = m_Dp[CurLen - 1];
            const size_t PrevMaxBudget = (CurLen - 2) * MaxLevel;
            for (size_t u = 0; u < NumStart; ++u)
            {
                for (const auto& Edge : m_Transitions[u])
                {
                    if (Edge.TargetStartIndex == kNoStartIndex)
                    {
                        continue;
                    }
                    const auto& TargetRow = PrevDp[Edge.TargetStartIndex];
                    const size_t EdgeLvl = Edge.Level;
                    for (size_t b = 0; b <= PrevMaxBudget; ++b)
                    {
                        if (TargetRow[b] != 0)
                        {
                            CurDp[u][b + EdgeLvl] += TargetRow[b];
                        }
                    }
                }
            }
        }

        std::vector<mpz_class> LevelCounts(MaxTotalBudget + 1, mpz_class(0));
        mpz_class LengthTotal = 0;
        for (size_t u = 0; u < NumStart; ++u)
        {
            const size_t StartLvl = m_StartChars[u].Level;
            for (size_t b = 0; b <= SuffixMaxBudget; ++b)
            {
                if (CurDp[u][b] != 0)
                {
                    LevelCounts[b + StartLvl] += CurDp[u][b];
                    LengthTotal += CurDp[u][b];
                }
            }
        }

        if (LengthTotal == 0)
        {
            m_ExhaustedLength = true;
            break;
        }

        m_Dp.push_back(std::move(CurDp));
        m_LengthLevelCounts.push_back(std::move(LevelCounts));
        m_LengthPrefixSums.push_back(m_LengthPrefixSums.back() + LengthTotal);
    }
}

std::optional<std::vector<uint32_t>>
MarkovWordGenerator::UnrankCodepoints(
    const mpz_class& Value
) const
{
    if (!m_Loaded || m_StartChars.empty() || Value < 0)
    {
        return std::nullopt;
    }

    EnsureLength(1);
    while (Value >= m_LengthPrefixSums.back())
    {
        if (m_ExhaustedLength)
        {
            return std::nullopt;
        }
        EnsureLength(m_LengthPrefixSums.size());
    }

    // Find length L >= 1 such that m_LengthPrefixSums[L - 1] <= Value < m_LengthPrefixSums[L].
    const auto It = std::upper_bound(m_LengthPrefixSums.begin(), m_LengthPrefixSums.end(), Value);
    const size_t Length = static_cast<size_t>(std::distance(m_LengthPrefixSums.begin(), It));
    mpz_class Offset = Value - m_LengthPrefixSums[Length - 1];

    // Find quantized total level B within length L.
    const auto& LevelCounts = m_LengthLevelCounts[Length];
    size_t Budget = 0;
    for (; Budget < LevelCounts.size(); ++Budget)
    {
        if (Offset < LevelCounts[Budget])
        {
            break;
        }
        Offset -= LevelCounts[Budget];
    }
    if (Budget >= LevelCounts.size())
    {
        return std::nullopt;
    }

    std::vector<uint32_t> Codepoints;
    Codepoints.reserve(Length);

    // Select start character c_0.
    size_t CurrentStartIdx = kNoStartIndex;
    size_t RemBudget = 0;
    for (size_t u = 0; u < m_StartChars.size(); ++u)
    {
        const size_t StartLvl = m_StartChars[u].Level;
        if (StartLvl > Budget)
        {
            continue;
        }

        if (Length == 1)
        {
            if (StartLvl == Budget)
            {
                if (Offset == 0)
                {
                    CurrentStartIdx = u;
                    RemBudget = 0;
                    break;
                }
                Offset -= 1;
            }
        }
        else
        {
            const size_t SubBudget = Budget - StartLvl;
            const auto& DpRow = m_Dp[Length][u];
            if (SubBudget >= DpRow.size())
            {
                continue;
            }
            const mpz_class& Count = DpRow[SubBudget];
            if (Offset < Count)
            {
                CurrentStartIdx = u;
                RemBudget = SubBudget;
                break;
            }
            Offset -= Count;
        }
    }

    if (CurrentStartIdx == kNoStartIndex)
    {
        return std::nullopt;
    }

    Codepoints.push_back(m_StartChars[CurrentStartIdx].Char);

    // Select remaining characters c_1 .. c_{Length - 1}.
    for (size_t Step = 1; Step < Length; ++Step)
    {
        const size_t RemLen = Length - Step;
        bool Found = false;
        for (const auto& Edge : m_Transitions[CurrentStartIdx])
        {
            const size_t EdgeLvl = Edge.Level;
            if (EdgeLvl > RemBudget)
            {
                continue;
            }

            if (RemLen == 1)
            {
                if (EdgeLvl == RemBudget)
                {
                    if (Offset == 0)
                    {
                        Codepoints.push_back(Edge.Char);
                        CurrentStartIdx = Edge.TargetStartIndex;
                        RemBudget = 0;
                        Found = true;
                        break;
                    }
                    Offset -= 1;
                }
            }
            else if (Edge.TargetStartIndex != kNoStartIndex)
            {
                const size_t SubBudget = RemBudget - EdgeLvl;
                const auto& DpRow = m_Dp[RemLen][Edge.TargetStartIndex];
                if (SubBudget >= DpRow.size())
                {
                    continue;
                }
                const mpz_class& Count = DpRow[SubBudget];
                if (Offset < Count)
                {
                    Codepoints.push_back(Edge.Char);
                    CurrentStartIdx = Edge.TargetStartIndex;
                    RemBudget = SubBudget;
                    Found = true;
                    break;
                }
                Offset -= Count;
            }
        }

        if (!Found)
        {
            return std::nullopt;
        }
    }

    return Codepoints;
}

const size_t
MarkovWordGenerator::WriteCodepoints(
    std::span<char> Destination,
    const std::vector<uint32_t>& Codepoints,
    bool Reverse
) const
{
    std::string Encoded;
    Encoded.reserve(Codepoints.size());
    if (Reverse)
    {
        for (auto It = Codepoints.rbegin(); It != Codepoints.rend(); ++It)
        {
            Util::AppendUTF8(Encoded, *It);
        }
    }
    else
    {
        for (uint32_t Cp : Codepoints)
        {
            Util::AppendUTF8(Encoded, Cp);
        }
    }

    if (Encoded.size() > Destination.size())
    {
        return static_cast<size_t>(-1);
    }

    std::copy(Encoded.begin(), Encoded.end(), Destination.begin());
    return Encoded.size();
}

std::string
MarkovWordGenerator::FormatWord(
    const std::vector<uint32_t>& Codepoints,
    bool Reverse
) const
{
    std::string Word;
    Word.reserve(Codepoints.size());
    if (Reverse)
    {
        for (auto It = Codepoints.rbegin(); It != Codepoints.rend(); ++It)
        {
            Util::AppendUTF8(Word, *It);
        }
    }
    else
    {
        for (uint32_t Cp : Codepoints)
        {
            Util::AppendUTF8(Word, Cp);
        }
    }
    return Word;
}

void
MarkovWordGenerator::Reset(
    void
)
{
    m_SeqInitialized = false;
    m_NextIndex = 0;
    m_EndIndex = 0;
    m_HasEndIndex = false;
}

std::string
MarkovWordGenerator::GenerateWord(
    void
)
{
    if (!m_Loaded && !LoadModel())
    {
        return "";
    }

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
                std::cerr << "MarkovWordGenerator min length exceeds max length." << std::endl;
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

    const auto Codepoints = UnrankCodepoints(m_NextIndex);
    if (!Codepoints.has_value())
    {
        return "";
    }

    m_NextIndex += 1;
    return FormatWord(*Codepoints, false);
}

const std::string
MarkovWordGenerator::Generate(
    const uint64_t Value
)
{
    return Generate(Util::ToMpz(Value));
}

const std::string
MarkovWordGenerator::GenerateReversed(
    const uint64_t Value
)
{
    return GenerateReversed(Util::ToMpz(Value));
}

const std::string
MarkovWordGenerator::Generate(
    const __uint128_t Value
)
{
    return Generate(Util::ToMpz(Value));
}

const std::string
MarkovWordGenerator::GenerateReversed(
    const __uint128_t Value
)
{
    return GenerateReversed(Util::ToMpz(Value));
}

const std::string
MarkovWordGenerator::Generate(
    const mpz_class& Value
)
{
    if (!m_Loaded && !LoadModel())
    {
        return "";
    }

    const auto Codepoints = UnrankCodepoints(Value);
    if (!Codepoints.has_value())
    {
        return "";
    }
    return FormatWord(*Codepoints, false);
}

const std::string
MarkovWordGenerator::GenerateReversed(
    const mpz_class& Value
)
{
    if (!m_Loaded && !LoadModel())
    {
        return "";
    }

    const auto Codepoints = UnrankCodepoints(Value);
    if (!Codepoints.has_value())
    {
        return "";
    }
    return FormatWord(*Codepoints, true);
}

const size_t
MarkovWordGenerator::Generate(
    std::span<char> Destination,
    const mpz_class& Value
)
{
    if (!m_Loaded && !LoadModel())
    {
        return static_cast<size_t>(-1);
    }

    const auto Codepoints = UnrankCodepoints(Value);
    if (!Codepoints.has_value())
    {
        return static_cast<size_t>(-1);
    }
    return WriteCodepoints(Destination, *Codepoints, false);
}

const size_t
MarkovWordGenerator::GenerateReversed(
    std::span<char> Destination,
    const mpz_class& Value
)
{
    if (!m_Loaded && !LoadModel())
    {
        return static_cast<size_t>(-1);
    }

    const auto Codepoints = UnrankCodepoints(Value);
    if (!Codepoints.has_value())
    {
        return static_cast<size_t>(-1);
    }
    return WriteCodepoints(Destination, *Codepoints, true);
}

const size_t
MarkovWordGenerator::Generate(
    std::span<char> Destination,
    const __uint128_t Value
)
{
    return Generate(Destination, Util::ToMpz(Value));
}

const size_t
MarkovWordGenerator::GenerateReversed(
    std::span<char> Destination,
    const __uint128_t Value
)
{
    return GenerateReversed(Destination, Util::ToMpz(Value));
}

const size_t
MarkovWordGenerator::Generate(
    std::span<char> Destination,
    const uint64_t Value
)
{
    return Generate(Destination, Util::ToMpz(Value));
}

const size_t
MarkovWordGenerator::GenerateReversed(
    std::span<char> Destination,
    const uint64_t Value
)
{
    return GenerateReversed(Destination, Util::ToMpz(Value));
}

const mpz_class
MarkovWordGenerator::Parse(
    std::string_view Word
) const
{
    if (!m_Loaded || m_StartChars.empty() || Word.empty())
    {
        return mpz_class(-1);
    }

    const auto Decoded = Util::DecodeUTF8(Word);
    if (!Decoded.has_value() || Decoded->empty())
    {
        return mpz_class(-1);
    }

    const auto& Codepoints = *Decoded;
    const size_t Length = Codepoints.size();

    const auto StartIt = m_CharToStartIndex.find(Codepoints[0]);
    if (StartIt == m_CharToStartIndex.end())
    {
        return mpz_class(-1);
    }

    const size_t StartIdx = StartIt->second;
    size_t TotalBudget = m_StartChars[StartIdx].Level;

    std::vector<size_t> StartIndices;
    std::vector<size_t> EdgeIndices;
    StartIndices.reserve(Length);
    EdgeIndices.reserve(Length - 1);
    StartIndices.push_back(StartIdx);

    size_t CurStartIdx = StartIdx;
    for (size_t i = 1; i < Length; ++i)
    {
        const auto& Row = m_Transitions[CurStartIdx];
        size_t FoundEdgeIdx = kNoStartIndex;
        for (size_t k = 0; k < Row.size(); ++k)
        {
            if (Row[k].Char == Codepoints[i])
            {
                FoundEdgeIdx = k;
                break;
            }
        }
        if (FoundEdgeIdx == kNoStartIndex)
        {
            return mpz_class(-1);
        }

        const auto& Edge = Row[FoundEdgeIdx];
        if (i + 1 < Length && Edge.TargetStartIndex == kNoStartIndex)
        {
            return mpz_class(-1);
        }

        EdgeIndices.push_back(FoundEdgeIdx);
        TotalBudget += Edge.Level;
        CurStartIdx = Edge.TargetStartIndex;
        StartIndices.push_back(CurStartIdx);
    }

    EnsureLength(Length);
    if (Length >= m_LengthPrefixSums.size())
    {
        return mpz_class(-1);
    }

    mpz_class Index = m_LengthPrefixSums[Length - 1];

    // Add all words of this length with strictly smaller total quantized level.
    const auto& LevelCounts = m_LengthLevelCounts[Length];
    for (size_t b = 0; b < TotalBudget; ++b)
    {
        Index += LevelCounts[b];
    }

    // Add all start characters preceding StartIdx that can achieve TotalBudget.
    for (size_t u = 0; u < StartIdx; ++u)
    {
        const size_t StartLvl = m_StartChars[u].Level;
        if (StartLvl > TotalBudget)
        {
            continue;
        }
        if (Length == 1)
        {
            if (StartLvl == TotalBudget)
            {
                Index += 1;
            }
        }
        else
        {
            const size_t SubBudget = TotalBudget - StartLvl;
            const auto& DpRow = m_Dp[Length][u];
            if (SubBudget < DpRow.size())
            {
                Index += DpRow[SubBudget];
            }
        }
    }

    // Add all preceding transitions at each step.
    size_t RemBudget = TotalBudget - m_StartChars[StartIdx].Level;
    for (size_t i = 1; i < Length; ++i)
    {
        const size_t PrevStartIdx = StartIndices[i - 1];
        const size_t ChosenEdgeIdx = EdgeIndices[i - 1];
        const size_t RemLen = Length - i;
        const auto& Row = m_Transitions[PrevStartIdx];

        for (size_t k = 0; k < ChosenEdgeIdx; ++k)
        {
            const auto& Edge = Row[k];
            const size_t EdgeLvl = Edge.Level;
            if (EdgeLvl > RemBudget)
            {
                continue;
            }
            if (RemLen == 1)
            {
                if (EdgeLvl == RemBudget)
                {
                    Index += 1;
                }
            }
            else if (Edge.TargetStartIndex != kNoStartIndex)
            {
                const size_t SubBudget = RemBudget - EdgeLvl;
                const auto& DpRow = m_Dp[RemLen][Edge.TargetStartIndex];
                if (SubBudget < DpRow.size())
                {
                    Index += DpRow[SubBudget];
                }
            }
        }

        RemBudget -= Row[ChosenEdgeIdx].Level;
    }

    return Index;
}

const mpz_class
MarkovWordGenerator::ParseReversed(
    std::string_view Word
) const
{
    const auto Decoded = Util::DecodeUTF8(Word);
    if (!Decoded.has_value() || Decoded->empty())
    {
        return mpz_class(-1);
    }

    std::string Reversed;
    Reversed.reserve(Word.size());
    for (auto It = Decoded->rbegin(); It != Decoded->rend(); ++It)
    {
        Util::AppendUTF8(Reversed, *It);
    }
    return Parse(Reversed);
}

const __uint128_t
MarkovWordGenerator::Parse128(
    std::string_view Word
) const
{
    return Util::MpzToUint128(Parse(Word));
}

const __uint128_t
MarkovWordGenerator::ParseReversed128(
    std::string_view Word
) const
{
    return Util::MpzToUint128(ParseReversed(Word));
}

const uint64_t
MarkovWordGenerator::Parse64(
    std::string_view Word
) const
{
    return Util::MpzToUint64(Parse(Word));
}

const uint64_t
MarkovWordGenerator::ParseReversed64(
    std::string_view Word
) const
{
    return Util::MpzToUint64(ParseReversed(Word));
}

void
MarkovWordGenerator::WordLengthIndex(
    const size_t WordLength,
    uint64_t& Index
) const
{
    Index = WordLengthIndex64(WordLength);
}

void
MarkovWordGenerator::WordLengthIndex(
    const size_t WordLength,
    __uint128_t& Index
) const
{
    Index = WordLengthIndex128(WordLength);
}

void
MarkovWordGenerator::WordLengthIndex(
    const size_t WordLength,
    mpz_class& Index
) const
{
    Index = WordLengthIndex(WordLength);
}

const mpz_class
MarkovWordGenerator::WordLengthIndex(
    const size_t WordLength
) const
{
    if (!m_Loaded || WordLength <= 1)
    {
        return mpz_class(0);
    }

    EnsureLength(WordLength - 1);
    if (WordLength - 1 < m_LengthPrefixSums.size())
    {
        return m_LengthPrefixSums[WordLength - 1];
    }
    return m_LengthPrefixSums.back();
}

const uint64_t
MarkovWordGenerator::WordLengthIndex64(
    const size_t WordLength
) const
{
    return Util::MpzToUint64(WordLengthIndex(WordLength));
}

const __uint128_t
MarkovWordGenerator::WordLengthIndex128(
    const size_t WordLength
) const
{
    return Util::MpzToUint128(WordLengthIndex(WordLength));
}