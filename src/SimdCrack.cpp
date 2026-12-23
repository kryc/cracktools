//
//  SimdCrack.cpp
//  SimdCrack
//
//  Created by Kryc on 13/09/2020.
//  Copyright © 2020 Kryc. All rights reserved.
//

#include <algorithm>
#include <chrono>
#include <fstream>
#include <cinttypes>
#include <gmp.h>
#include <mutex>
#include <span>
#include <sys/mman.h>

#include "SimdCrack.hpp"
#include "Rules.hpp"
#include "SimdHashBuffer.hpp"
#include "Util.hpp"
#include "WordGenerator.hpp"

#include "simdhash.h"

SimdCrack::~SimdCrack(
    void
)
{
    if (m_BinaryFd == nullptr)
    {
        free(m_Targets);
    }
    else
    {
        munmap(m_Targets, m_TargetsCount * m_HashWidth);
        fclose(m_BinaryFd);
    }
}

std::string
SimdCrack::GenerateWord(
    const mpz_class& Index
)
{
    return std::visit([&](auto& Generator) {
        return Generator.Generate(Index);
    }, m_Generator);
}

mpz_class
SimdCrack::ParseWord(
    std::string_view Word
) const
{
    return std::visit([&](const auto& Generator) {
        return Generator.Parse(Word);
    }, m_Generator);
}

mpz_class
SimdCrack::GetWordLengthIndex(
    const size_t WordLength
) const
{
    return std::visit([&](const auto& Generator) {
        return Generator.WordLengthIndex(WordLength);
    }, m_Generator);
}

void
SimdCrack::InitAndRun(
    void
)
{
    if (m_Threads == 0)
    {
        m_Threads = std::max(1u, std::thread::hardware_concurrency());
    }

    if (m_Min > m_Max)
    {
        std::cerr << "Minimum length cannot exceed maximum length" << std::endl;
        return;
    }

    if (!m_MarkovPath.empty())
    {
        MarkovWordGenerator Markov(m_MarkovPath.string());
        if (m_MinProbability > 0.0)
        {
            Markov.SetMinProbability(m_MinProbability);
        }
        if (m_CharsetSpecified)
        {
            Markov.SetCharset(m_Charset);
        }
        if (!Markov.LoadModel())
        {
            return;
        }
        m_Generator.emplace<AffixWordGenerator<MarkovWordGenerator>>(std::move(Markov));
    }
    else
    {
        m_Generator.emplace<AffixWordGenerator<WordGenerator>>(WordGenerator(m_Charset));
    }

    const bool AffixesLoaded = std::visit([&](auto& Generator) {
        for (const auto& Prefix : m_Prefixes)
        {
            if (!Generator.AddPrefixOrFile(Prefix))
            {
                return false;
            }
        }
        for (const auto& Postfix : m_Postfixes)
        {
            if (!Generator.AddPostfixOrFile(Postfix))
            {
                return false;
            }
        }
        return true;
    }, m_Generator);
    if (!AffixesLoaded)
    {
        return;
    }

    m_Resume = GetWordLengthIndex(m_Min);

    m_Limit = GetWordLengthIndex(m_Max + 1);

    if (!m_ResumeString.empty())
    {
        m_Resume = ParseWord(m_ResumeString);
        if (m_Resume < 0)
        {
            std::cerr << "Resume word is not valid for the configured generator: " << m_ResumeString << std::endl;
            return;
        }
        std::cout << "Resuming from '" << m_ResumeString << "' (Index " << m_Resume.get_str() << ") " << std::endl;
    }

    if(!ProcessHashList())
    {
        return;
    }

    if (!m_RulesFile.empty() && !LoadRulesFile())
    {
        return;
    }

    if (!m_MarkovPath.empty())
    {
        std::cerr << "Using Markov model: " << m_MarkovPath << std::endl;
        if (m_CharsetSpecified)
        {
            std::cerr << "Using character set filter: " << m_Charset << std::endl;
        }
    }
    else
    {
        std::cerr << "Using character set: " << m_Charset << std::endl;
    }

    //
    // Open the output file handle
    //
    if(!m_Outfile.empty())
    {
        m_OutfileStream.open(m_Outfile, std::ofstream::out | std::ofstream::app);
    }

    m_DispatchPool = dispatch::CreateDispatchPool("pool", m_Threads);

    std::cerr << "Starting cracking using " << m_Threads << " threads" << std::endl;

    for (size_t i = 0; i < m_Threads; i++)
    {
        mpz_class start(m_Resume + i + 1);

        if (m_Rules.empty())
        {
            m_DispatchPool->PostTask(
                dispatch::bind(
                    &SimdCrack::GenerateBlocks,
                    this,
                    i,
                    std::move(start),
                    m_Threads
                )
            );
        }
        else
        {
            m_DispatchPool->PostTask(
                dispatch::bind(
                    &SimdCrack::GenerateRuleBlocks,
                    this,
                    i,
                    std::move(start),
                    m_Threads,
                    0
                )
            );
        }
    }
}

bool
SimdCrack::LoadRulesFile(
    void
)
{
    std::ifstream Input(m_RulesFile);
    if (!Input.is_open())
    {
        std::cerr << "Unable to open rules file: " << m_RulesFile << std::endl;
        return false;
    }

    m_Rules.clear();
    std::string Rule;
    while (std::getline(Input, Rule))
    {
        if (!Rule.empty() && Rule.back() == '\r') Rule.pop_back();

        const size_t First = Rule.find_first_not_of(" \t\r");
        if (First == std::string::npos || Rule[First] == '#') continue;

        m_Rules.push_back(Rules::Compile(Rule));
    }

    if (Input.bad())
    {
        std::cerr << "Unable to read rules file: " << m_RulesFile << std::endl;
        return false;
    }

    if (m_Rules.empty())
    {
        std::cerr << "No rules found in: " << m_RulesFile << std::endl;
        return false;
    }

    std::cerr << "Loaded " << m_Rules.size() << " rules from " << m_RulesFile << std::endl;
    return true;
}

inline bool
SimdCrack::AddHashToList(
    std::span<const uint8_t> Hash
)
{
    // Add the hash to the end of the targetsvector
    m_TargetsVector.insert(
        m_TargetsVector.end(),
        Hash.begin(),
        Hash.end()
    );

    m_TargetsCount++;
    m_TargetsSize += m_HashWidth;
    return true;
}

bool
SimdCrack::AddHashToList(
    const std::string_view Hash
)
{
    auto nexthash = Util::ParseHex(Hash);
    return AddHashToList(nexthash);
}

bool
ValidHexHashes(
    std::vector<std::string_view> Hashes
)
{
    for (auto & hex : Hashes)
    {
        if (!Util::IsHex(hex))
        {
            return false;
        }
    }
    return true;
}

bool
SimdCrack::ProcessHashList(
    void
)
{
    if (m_Target.empty())
    {
        std::cerr << "No target specified" << std::endl;
        return false;
    }

    std::filesystem::path targetPath = m_Target.at(0);

    m_HashList.SetBitmaskSize(m_BitmaskSize);

    if (m_Target.size() == 1 && targetPath.extension() == ".txt")
    {
        std::cerr << "Processing hash list" << std::endl;
        std::ifstream infile(targetPath);
        std::string line;
        while (std::getline(infile, line))
        {
            if (line.size() != m_HashWidth * 2)
            {
                std::cerr << "Invalid hash found, ignoring " << line.size() << "!=" << m_HashWidth*2 << ": \"" << line << "\"" << std::endl;
                continue;
            }

            if(!AddHashToList(std::move(line)))
            {
                return false;
            }
        }

        m_HashList.Initialize(
            m_TargetsVector,
            m_HashWidth,
            true
        );
    }
    else if (m_Target.size() == 1 && targetPath.extension() == ".bin")
    {
        m_TargetsSize = std::filesystem::file_size(targetPath);
        m_TargetsCount = m_TargetsSize / m_HashWidth;
        m_BinaryFd = fopen(targetPath.c_str(), "rb");
        m_Targets = (uint8_t*)mmap(nullptr, m_TargetsSize, PROT_READ, MAP_SHARED, fileno(m_BinaryFd), 0);
        if (m_Targets == MAP_FAILED)
        {
            std::cerr << "Error mapping hash list file" << std::endl;
            return false;
        }
        // Inform the kernel that we will be performing random accesses at all offsets
        auto ret = madvise(m_Targets, m_TargetsSize, MADV_RANDOM | MADV_WILLNEED);
        if (ret != 0)
        {
            std::cerr << "Madvise not happy" << std::endl;
        }

        m_HashList.Initialize(
            m_Targets,
            m_TargetsSize,
            m_HashWidth,
            false
        );
    }
    else if (ValidHexHashes(m_Target))
    {
        for (auto& target : m_Target)
        {
            if (!AddHashToList(&target[0]))
            {
                return false;
            }
        }

        m_HashList.Initialize(
            m_TargetsVector,
            m_HashWidth,
            true
        );
    }
    else
    {
        std::cerr << "Invalid target specified" << std::endl;
        return false;
    }

    return true;
}

void
SimdCrack::FoundResults(
    std::vector<std::tuple<std::string, std::string>> Results
)
{
    assert(dispatch::CurrentDispatcher() == dispatch::GetDispatcher("main").get());

    m_Found += Results.size();

    // Output them
    for (auto& [h, w] : Results){
        if (m_OutfileStream.is_open())
        {
            m_OutfileStream << h << m_Separator << (m_Hexlify ? Util::Hexlify(w) : w) << std::endl;
        }
        else
        {
            std::cout << h << m_Separator << (m_Hexlify ? Util::Hexlify(w) : w) << std::endl;
        }
    }

    m_LastWord = std::get<1>(Results.back());

    // Check if we have found all targets
    if (m_Found == m_TargetsCount)
    {
        // Stop the pool
        m_DispatchPool->Stop();
        m_DispatchPool->Wait();

        // Stop the current (main) dispatcher
        dispatch::CurrentDispatcher()->Stop();
    }
}

void
SimdCrack::ThreadCompleted(
    const size_t ThreadId
)
{
    m_ThreadsCompleted++;
    if (m_ThreadsCompleted == m_Threads)
    {
        std::cerr << std::endl << "Input space exhausted" << std::endl;
        // Stop the pool
        if (m_DispatchPool != nullptr)
        {
            m_DispatchPool->Stop();
            m_DispatchPool->Wait();
        }

        // Stop the current (main) dispatcher
        dispatch::CurrentDispatcher()->Stop();
    }
}

void
SimdCrack::GenerateBlocks(
    const size_t ThreadId,
    const mpz_class Start,
    const size_t Step
)
{
    mpz_class index(Start);
    SimdHashBufferFixed<MAX_OPTIMIZED_BUFFER_SIZE> words;
    std::array<uint8_t, MAX_HASH_SIZE * MAX_LANES> hashes;
    std::span<uint8_t, MAX_HASH_SIZE * MAX_LANES> hashspan(hashes);
    std::vector<std::tuple<std::string, std::string>> results;

    // Check if we should end
    if (index >= m_Limit)
    {
        dispatch::PostTaskToDispatcher(
            "main",
            dispatch::bind(
                &SimdCrack::ThreadCompleted,
                this,
                ThreadId
            )
        );
        return;
    }

    auto start = std::chrono::system_clock::now();

    for (
        size_t counter = 0;
        counter < m_Blocksize && index < m_Limit;
        counter++
    )
    {
        size_t validLanes = 0;
        for (size_t i = 0; i < SimdLanes(); i++)
        {
            if (index < m_Limit)
            {
                const std::string word = GenerateWord(index);
                words.Set(i, word);
                validLanes = i + 1;
            }
            else
            {
                words.Set(i, "");
            }
            index += Step;
        }

        SimdHashOptimized(
            m_Algorithm,
            words.GetLengths(),
            words.ConstBuffers(),
            &hashes[0]
        );
        
        for (size_t i = 0; i < validLanes; i++)
        {
            auto hash = hashspan.subspan(i * m_HashWidth, m_HashWidth);

            if (m_HashList.Lookup(hash))
            {
                results.push_back({
                    Util::ToHex(hash),
                    words.GetString(i)
                });
            }
        }
    }

    auto end = std::chrono::system_clock::now();
    auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);

    if (!results.empty())
    {
        dispatch::PostTaskToDispatcher(
            "main",
            dispatch::bind(
                &SimdCrack::FoundResults,
                this,
                std::move(results)
            )
        );
    }

    dispatch::PostTaskToDispatcher(
        "main",
        dispatch::bind(
            &SimdCrack::ThreadPulse,
            this,
            ThreadId,
            elapsed_ms.count(),
            index
        )
    );

    dispatch::PostTaskFast(
        dispatch::bind(
            &SimdCrack::GenerateBlocks,
            this,
            ThreadId,
            index,
            Step
        )
    );
}

void
SimdCrack::GenerateRuleBlocks(
    const size_t ThreadId,
    const mpz_class Start,
    const size_t Step,
    const size_t StartRule
)
{
    mpz_class Index(Start);
    size_t RuleIndex = StartRule;
    SimdHashBufferFixed<Rules::MAX_PASSWORD_SIZE> Words;
    std::array<uint8_t, MAX_HASH_SIZE * MAX_LANES> Hashes;
    std::span<uint8_t, MAX_HASH_SIZE * MAX_LANES> HashSpan(Hashes);
    std::vector<std::tuple<std::string, std::string>> Results;

    if (Index >= m_Limit)
    {
        dispatch::PostTaskToDispatcher(
            "main",
            dispatch::bind(
                &SimdCrack::ThreadCompleted,
                this,
                ThreadId
            )
        );
        return;
    }

    auto StartTime = std::chrono::system_clock::now();
    size_t RuleAttempts = 0;
    const size_t MaxRuleAttempts = m_Blocksize * SimdLanes();
    std::string Input = GenerateWord(Index);

    for (size_t Counter = 0;
         Counter < m_Blocksize && Index < m_Limit && RuleAttempts < MaxRuleAttempts;
         Counter++)
    {
        std::array<bool, MAX_LANES> Valid{};
        bool AnyValid = false;
        bool CanUseOptimizedHash = true;

        for (size_t Lane = 0; Lane < SimdLanes(); Lane++)
        {
            bool CandidateFound = false;

            while (Index < m_Limit && !CandidateFound && RuleAttempts < MaxRuleAttempts)
            {
                const Rules::Result RuleResult = Rules::Apply(Input, m_Rules[RuleIndex]);
                RuleAttempts++;
                RuleIndex++;

                if (RuleIndex == m_Rules.size())
                {
                    RuleIndex = 0;
                    Index += Step;
                    if (Index < m_Limit && RuleAttempts < MaxRuleAttempts)
                    {
                        Input = GenerateWord(Index);
                    }
                }

                if (!RuleResult.Succeeded()) continue;

                Words.Set(Lane, RuleResult.word);
                Valid[Lane] = true;
                AnyValid = true;
                CandidateFound = true;
                CanUseOptimizedHash &= RuleResult.word.size() <= MAX_OPTIMIZED_BUFFER_SIZE;
            }

            if (!CandidateFound) Words.Set(Lane, "");
        }

        if (!AnyValid) break;

        if (CanUseOptimizedHash)
        {
            SimdHashOptimized(
                m_Algorithm,
                Words.GetLengths(),
                Words.ConstBuffers(),
                &Hashes[0]
            );
        }
        else
        {
            SimdHash(
                m_Algorithm,
                Words.GetLengths(),
                Words.ConstBuffers(),
                &Hashes[0]
            );
        }

        for (size_t Lane = 0; Lane < SimdLanes(); Lane++)
        {
            if (!Valid[Lane]) continue;

            auto Hash = HashSpan.subspan(Lane * m_HashWidth, m_HashWidth);
            if (m_HashList.Lookup(Hash))
            {
                Results.push_back({
                    Util::ToHex(Hash),
                    Words.GetString(Lane)
                });
            }
        }
    }

    auto EndTime = std::chrono::system_clock::now();
    auto ElapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(EndTime - StartTime);

    if (!Results.empty())
    {
        dispatch::PostTaskToDispatcher(
            "main",
            dispatch::bind(
                &SimdCrack::FoundResults,
                this,
                std::move(Results)
            )
        );
    }

    dispatch::PostTaskToDispatcher(
        "main",
        dispatch::bind(
            &SimdCrack::ThreadPulse,
            this,
            ThreadId,
            ElapsedMs.count(),
            Index
        )
    );

    dispatch::PostTaskFast(
        dispatch::bind(
            &SimdCrack::GenerateRuleBlocks,
            this,
            ThreadId,
            Index,
            Step,
            RuleIndex
        )
    );
}

void
SimdCrack::ThreadPulse(
    const size_t ThreadId,
    const uint64_t BlockTime,
    const mpz_class Last
)
{
    assert(dispatch::CurrentDispatcher() == dispatch::GetDispatcher("main").get());

    m_BlocksCompleted++;
    m_LastBlockMs[ThreadId] = BlockTime;

    if (!m_Outfile.empty() && ThreadId == 0)
    {
        std::string DiffFactor;
        auto lower = GetWordLengthIndex(m_Min);
        mpz_class diff = Last - lower;
        diff = Util::NumFactor(diff, DiffFactor);

        uint64_t averageMs = 0;
        for (auto const& [thread, val] : m_LastBlockMs)
        {
            averageMs += val;
        }
        averageMs /= m_Threads;
        
        double hashesPerSec = (double)(m_Blocksize * 1000 * m_Threads) / averageMs;
        std::string multiplechar;
        hashesPerSec = Util::NumFactor(hashesPerSec, multiplechar);

        std::string Progress = std::format("#:{}{}", diff.get_str(), DiffFactor);
        if (m_MaxSpecified)
        {
            std::string TotalFactor;
            const auto Upper = GetWordLengthIndex(m_Max + 1);
            mpz_class Total = Upper - lower;
            const mpf_class Percent = (mpf_class(Last - lower) * 100) / Total;
            Total = Util::NumFactor(Total, TotalFactor);
            Progress = std::format(
                "#:{}{}/{}{} ({:.1f}%)",
                diff.get_str(),
                DiffFactor,
                Total.get_str(),
                TotalFactor,
                Percent.get_d()
            );
        }

        // Print the status. Without an explicit maximum the total keyspace is
        // intentionally omitted because it is both enormous and uninformative.
        const std::string CurrentWord = (Last < m_Limit) ? GenerateWord(Last) : std::string{};
        std::string status = std::format(
            "H/s: {:.1f}{} C:{}/{} L:\"{}\" C:\"{}\" {}",
            hashesPerSec,
            multiplechar,
            m_Found,
            m_TargetsCount,
            m_LastWord,
            CurrentWord,
            Progress
        );

        std::cerr << "\r" << status << std::flush;
    }
}