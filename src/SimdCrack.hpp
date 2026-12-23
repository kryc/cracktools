//
//  SimdCrack.hpp
//  SimdCrack
//
//  Created by Kryc on 14/09/2020.
//  Copyright © 2020 Kryc. All rights reserved.
//

#ifndef SimdCrack_hpp
#define SimdCrack_hpp

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <span>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

#include <gmpxx.h>

#include "AffixWordGenerator.hpp"
#include "HashList.hpp"
#include "MarkovWordGenerator.hpp"
#include "Rules.hpp"
#include "Util.hpp"
#include "WordGenerator.hpp"
#include "DispatchQueue.hpp"
#include "simdhash.h"

class SimdCrack
{
public:
    SimdCrack() = default;
    ~SimdCrack(void);
    void InitAndRun(void);
    void SetBlocksize(const size_t BlockSize) { m_Blocksize = BlockSize; }
    void SetAlgorithm(const HashAlgorithm Algo) { m_Algorithm = Algo; m_HashWidth = GetHashWidth(m_Algorithm); }
    void SetThreads(const size_t Threads) { m_Threads = Threads; }
    void SetOutFile(const std::filesystem::path Outfile) { m_Outfile = Outfile; }
    void SetResume(const std::string_view Resume) { m_ResumeString = Resume; }
    void SetRulesFile(const std::filesystem::path RulesFile) { m_RulesFile = RulesFile; }
    void SetPrefix(const std::string_view Prefix) { m_Prefixes.clear(); m_Prefixes.emplace_back(Prefix); }
    void SetPostfix(const std::string_view Postfix) { m_Postfixes.clear(); m_Postfixes.emplace_back(Postfix); }
    void AddPrefix(const std::string_view Prefix) { m_Prefixes.emplace_back(Prefix); }
    void AddPostfix(const std::string_view Postfix) { m_Postfixes.emplace_back(Postfix); }
    void SetCharset(const std::string_view Charset) { m_Charset = ParseCharset(Charset); m_CharsetSpecified = true; }
    void SetExtra(const std::string_view Charset) { m_Charset += ParseCharset(Charset); m_CharsetSpecified = true; }
    void SetMarkovModel(const std::filesystem::path ModelPath) { m_MarkovPath = ModelPath; }
    void SetMinProbability(const double MinProbability) { m_MinProbability = MinProbability; }
    void AddTarget(const std::string_view Target) { m_Target.push_back(Target); }
    void SetMin(const size_t Min) { m_Min = Min; }
    void SetMax(const size_t Max) { m_Max = Max; m_MaxSpecified = true; }
    void SetSeparator(const char Separator) { m_Separator = Separator; }
    void SetBitmaskSize(const size_t BitmaskSize) { m_BitmaskSize = BitmaskSize; }
    void SetHexlify(const bool Hexlify) { m_Hexlify = Hexlify; }
    const size_t GetBitmaskSize(void) const { return m_BitmaskSize; }
    const char GetSeparator(void) const { return m_Separator; }
    const bool GetHexlify(void) const { return m_Hexlify; }
private:
    void GenerateBlocks(const size_t ThreadId, const mpz_class Start, const size_t Step);
    void GenerateRuleBlocks(const size_t ThreadId, const mpz_class Start, const size_t Step, const size_t StartRule);
    void FoundResults(std::vector<std::tuple<std::string, std::string>> Results);
    bool LoadRulesFile(void);
    bool ProcessHashList(void);
    bool AddHashToList(const std::string_view Hash);
    bool AddHashToList(std::span<const uint8_t> Hash);
    void ThreadPulse(const size_t ThreadId, const uint64_t BlockTime, const mpz_class Last);
    void ThreadCompleted(const size_t ThreadId);
    std::string GenerateWord(const mpz_class& Index);
    mpz_class ParseWord(std::string_view Word) const;
    mpz_class GetWordLengthIndex(const size_t WordLength) const;

    dispatch::DispatcherPoolPtr m_DispatchPool;
    std::vector<std::string_view> m_Target;
    bool m_Hexlify = true;
    HashList m_HashList;
    std::variant<AffixWordGenerator<WordGenerator>, AffixWordGenerator<MarkovWordGenerator>> m_Generator;
    size_t m_Found = 0;
    size_t m_Threads = 0;
    size_t m_Blocksize = 512;
    HashAlgorithm m_Algorithm = HashAlgorithmUndefined;
    size_t m_HashWidth = SHA256_SIZE;
    FILE* m_BinaryFd = nullptr;
    std::vector<uint8_t> m_TargetsVector;
    uint8_t* m_Targets = nullptr;
    size_t   m_TargetsSize;
    size_t   m_TargetsCount = 0;
    std::vector<uint8_t*> m_TargetOffsets;
	std::vector<size_t> m_TargetCounts;
    size_t   m_BlocksCompleted;
    std::map<size_t, uint64_t> m_LastBlockMs;
    std::string m_LastWord;
    std::string m_Outfile;
    std::ofstream m_OutfileStream;
    mpz_class m_Resume;
    bool m_CharsetSpecified = false;
    std::filesystem::path m_MarkovPath;
    double m_MinProbability = 0.0;
    std::vector<std::string> m_Prefixes;
    std::vector<std::string> m_Postfixes;
    std::string m_Charset = ASCII;
    std::string_view m_ResumeString;
    std::filesystem::path m_RulesFile;
    std::vector<Rules::CompiledRule> m_Rules;
    size_t m_Min = 1;
    size_t m_Max = MAX_OPTIMIZED_BUFFER_SIZE;
    bool m_MaxSpecified = false;
    mpz_class m_Limit;
    size_t m_ThreadsCompleted = 0;
    char m_Separator = ':';
    size_t m_BitmaskSize = 16;
};

#endif // SimdCrack_hpp