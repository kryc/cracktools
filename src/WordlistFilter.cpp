#include "WordlistFilter.hpp"

#include <algorithm>
#include <deque>
#include <future>
#include <memory>
#include <optional>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "DispatchPool.hpp"
#include "Util.hpp"

namespace WordListFilter
{
namespace
{
constexpr size_t BatchBytes = 1024 * 1024;
constexpr size_t BatchLines = 8192;
constexpr size_t MaximumWorkers = 64;

struct Candidate
{
    std::string_view Key;
    std::optional<std::string_view> DecodedOutput;
};

struct Batch
{
    std::string_view MappedBytes;
    std::vector<std::string> Lines;
    // deque keeps SSO and heap-backed strings stable as more words are appended.
    std::deque<std::string> Storage;
    std::vector<Candidate> Candidates;
    Statistics Stats;
    size_t Bytes = 0;
    std::promise<void> Completed;
    std::future<void> Ready = Completed.get_future();

    std::string_view Keep(std::string Value)
    {
        Storage.push_back(std::move(Value));
        return Storage.back();
    }
};

bool HasLeadingOrTrailingWhitespace(const std::string_view Line, const bool IsHex)
{
    const auto IsWhitespace = [](unsigned char Byte) {
        return Byte == ' ' || (Byte >= '\t' && Byte <= '\r');
    };
    if (!IsHex)
        return !Line.empty() && (IsWhitespace(Line.front()) || IsWhitespace(Line.back()));

    const auto Hex = Line.substr(5, Line.size() - 6);
    return IsWhitespace(static_cast<unsigned char>(Util::ParseHexUint16(Hex.substr(0, 2))))
        || IsWhitespace(static_cast<unsigned char>(Util::ParseHexUint16(Hex.substr(Hex.size() - 2))));
}

void FilterLine(const std::string_view Input, Batch& Result, const Options& Settings)
{
    ++Result.Stats.Count;
    std::string_view Line = Input;
    bool IsHex = Util::IsHexlified(Line);
    const bool HasWhitespace = (Settings.StripWhitespace || Settings.KeepWhitespace)
        && HasLeadingOrTrailingWhitespace(Line, IsHex);
    if (Settings.StripWhitespace && HasWhitespace)
    {
        ++Result.Stats.Whitespace;
        return;
    }
    if (Settings.Strip)
    {
        if (IsHex)
        {
            auto Hex = Line.substr(5, Line.size() - 6);
            const auto Whitespace = [](std::string_view Byte) {
                return Byte == "20" || Byte == "09" || Byte == "0a" || Byte == "0A"
                    || Byte == "0d" || Byte == "0D";
            };
            while (!Hex.empty() && Whitespace(Hex.substr(0, 2))) Hex.remove_prefix(2);
            if (Hex.empty()) { ++Result.Stats.Stripped; return; }
            while (Whitespace(Hex.substr(Hex.size() - 2))) Hex.remove_suffix(2);
            if (Hex.size() != Line.size() - 6)
            {
                Line = Result.Keep("$HEX[" + std::string(Hex) + "]");
                ++Result.Stats.Stripped;
            }
        }
        else
        {
            const size_t First = Line.find_first_not_of(" \t\r\n");
            if (First == std::string_view::npos)
            {
                if (!Line.empty()) ++Result.Stats.Stripped;
                return;
            }
            const size_t Length = Line.find_last_not_of(" \t\r\n") - First + 1;
            if (Length != Line.size()) ++Result.Stats.Stripped;
            Line = Line.substr(First, Length);
        }
    }
    const size_t Length = IsHex ? (Line.size() - 6) / 2 : Line.size();
    if (Length < Settings.Min) { ++Result.Stats.Small; return; }
    if (Length > Settings.Max) { ++Result.Stats.Large; return; }
    // Preserve the existing order and counters, including both checks when requested.
    if (Settings.ASCIIOnly && !Util::IsPrintableASCIIHexlified(Line))
    {
        ++Result.Stats.Nonprintable;
        return;
    }
    if (Settings.PrintableOnly && !Util::IsPrintableUTF8Hexlified(Line))
    {
        ++Result.Stats.Nonprintable;
        return;
    }

    std::optional<std::string_view> Decoded;
    const auto Decode = [&]() -> std::string_view {
        if (!Decoded) Decoded = Result.Keep(Util::UnHexlify(Line));
        return *Decoded;
    };
    const bool IsEmail = (Settings.StripEmails || Settings.KeepEmails)
        && Util::IsLikelyValidEmail(IsHex ? Decode() : Line);
    if (Settings.StripEmails && IsEmail)
    {
        ++Result.Stats.Emails;
        return;
    }
    // Match the existing tool: hash filtering checks the current spelling, not a
    // decoded hex payload, and runs before printable hex words become plain text.
    const bool IsHash = (Settings.StripHashes || Settings.KeepHashes) && Util::IsLikelyValidHash(Line);
    if (Settings.StripHashes && IsHash)
    {
        ++Result.Stats.Hashes;
        return;
    }
    const bool Selected = (Settings.KeepEmails && IsEmail)
        || (Settings.KeepHashes && IsHash) || (Settings.KeepWhitespace && HasWhitespace);
    if (Settings.HasPositiveFilters() && !Selected)
    {
        ++Result.Stats.Unselected;
        return;
    }
    if (IsHex && !Util::NeedsHexlify(Decode()))
    {
        Line = *Decoded;
        IsHex = false;
    }
    if (IsHex && !Settings.NoHexlify)
    {
        const auto Hex = Line.substr(5, Line.size() - 6);
        if (std::any_of(Hex.begin(), Hex.end(), [](char C) { return C >= 'A' && C <= 'F'; }))
        {
            Line = Result.Keep("$HEX[" + Util::ToLower(Hex) + "]");
            ++Result.Stats.Lowered;
        }
    }
    Candidate Word{Line, std::nullopt};
    // Uniqueness compares Key before --no-hexlify decodes the final output.
    if (Settings.NoHexlify && IsHex) Word.DecodedOutput = Decode();
    Result.Candidates.push_back(Word);
}

void ProcessBatch(Batch& Result, const Options& Settings)
{
    if (!Result.Lines.empty())
    {
        for (const auto& Line : Result.Lines) FilterLine(Line, Result, Settings);
    }
    else
    {
        size_t Start = 0;
        while (Start < Result.MappedBytes.size())
        {
            const size_t End = Result.MappedBytes.find('\n', Start);
            FilterLine(Result.MappedBytes.substr(Start,
                End == std::string_view::npos ? End : End - Start), Result, Settings);
            if (End == std::string_view::npos) break;
            Start = End + 1;
        }
    }
    Result.Completed.set_value();
}

void AddStatistics(Statistics& Total, const Statistics& Batch)
{
    Total.Count += Batch.Count;
    Total.Small += Batch.Small;
    Total.Large += Batch.Large;
    Total.Stripped += Batch.Stripped;
    Total.Whitespace += Batch.Whitespace;
    Total.Nonprintable += Batch.Nonprintable;
    Total.Emails += Batch.Emails;
    Total.Hashes += Batch.Hashes;
    Total.Unselected += Batch.Unselected;
    Total.Lowered += Batch.Lowered;
}

class Pipeline
{
public:
    Pipeline(const Options& Settings, std::ostream& Output, Statistics& Stats,
        std::string& Error, const Progress& Report, size_t TotalBytes, size_t Workers)
        : m_Settings(Settings), m_Output(Output), m_Stats(Stats), m_Error(Error),
          m_Report(Report), m_TotalBytes(TotalBytes), m_Window(Workers * 2),
          m_Pool("wordlistfilter", Workers) {}

    bool Submit(std::shared_ptr<Batch> Work)
    {
        // The caller prepares at most one additional batch. Only a bounded window
        // can be queued/running/completed while an earlier batch blocks the writer.
        if (m_Pending.size() == m_Window && !WriteNext()) return false;
        m_Pending.push_back(Work);
        if (!m_Pool.TryPostTask([this, Work] { ProcessBatch(*Work, m_Settings); }))
        {
            m_Error = "Unable to dispatch wordlist filtering.";
            return false;
        }
        return true;
    }

    bool Finish()
    {
        while (!m_Pending.empty()) if (!WriteNext()) return false;
        m_Pool.Drain();
        if (!m_Pool.Wait()) { m_Error = "Unable to join filter workers."; return false; }
        if (m_Settings.MinCount > 0 && !EmitCountFiltered()) return false;
        if (!Flush()) return false;
        m_Output.flush();
        if (!m_Output.good()) { m_Error = "Unable to flush filter output."; return false; }
        if (m_Report) m_Report(m_Stats, m_ProcessedBytes, m_TotalBytes);
        return true;
    }

private:
    struct UniqueEntry
    {
        std::string Key;
        std::optional<std::string> DecodedOutput;
        size_t Count = 0;
    };

    bool Flush()
    {
        m_Output.write(m_Buffer.data(), static_cast<std::streamsize>(m_Buffer.size()));
        m_Buffer.clear();
        if (m_Output.good()) return true;
        m_Error = "Unable to write filter output.";
        return false;
    }

    bool EmitLine(std::string_view Key, std::string_view OutputLine)
    {
        // Preserve adjacent-retained-duplicate behavior, including the legacy
        // initially empty comparison key. This is not global deduplication.
        if (m_Settings.Unique)
        {
            if (Key == m_LastLine) { ++m_Stats.Unique; return true; }
            m_LastLine = Key;
        }
        m_Buffer += OutputLine;
        m_Buffer.push_back('\n');
        ++m_Stats.Written;
        if (m_Buffer.size() >= 65536 && !Flush()) return false;
        return true;
    }

    bool EmitCountFiltered()
    {
        for (const size_t Id : m_RetainedIds)
        {
            const auto& Entry = m_UniqueEntries[Id];
            if (Entry.Count <= m_Settings.MinCount)
            {
                ++m_Stats.BelowCount;
                continue;
            }
            const std::string_view OutputLine = Entry.DecodedOutput
                ? std::string_view(*Entry.DecodedOutput)
                : std::string_view(Entry.Key);
            if (!EmitLine(Entry.Key, OutputLine)) return false;
        }
        return true;
    }

    bool WriteNext()
    {
        auto Work = m_Pending.front();
        Work->Ready.get();
        AddStatistics(m_Stats, Work->Stats);
        if (m_Settings.MinCount > 0)
        {
            for (const auto& Word : Work->Candidates)
            {
                const auto It = m_KeyToId.find(Word.Key);
                size_t Id = 0;
                if (It == m_KeyToId.end())
                {
                    Id = m_UniqueEntries.size();
                    UniqueEntry Entry;
                    Entry.Key = std::string(Word.Key);
                    if (Word.DecodedOutput)
                    {
                        Entry.DecodedOutput = std::string(*Word.DecodedOutput);
                    }
                    Entry.Count = 1;
                    m_UniqueEntries.push_back(std::move(Entry));
                    m_KeyToId.emplace(std::string_view(m_UniqueEntries.back().Key), Id);
                }
                else
                {
                    Id = It->second;
                    ++m_UniqueEntries[Id].Count;
                }
                m_RetainedIds.push_back(Id);
            }
        }
        else
        {
            for (const auto& Word : Work->Candidates)
            {
                if (!EmitLine(Word.Key, Word.DecodedOutput.value_or(Word.Key))) return false;
            }
        }
        m_ProcessedBytes += Work->Bytes;
        m_Pending.pop_front();
        if (m_Report) m_Report(m_Stats, m_ProcessedBytes, m_TotalBytes);
        return true;
    }

    const Options& m_Settings;
    std::ostream& m_Output;
    Statistics& m_Stats;
    std::string& m_Error;
    const Progress& m_Report;
    size_t m_TotalBytes;
    size_t m_ProcessedBytes = 0;
    size_t m_Window;
    std::string m_Buffer;
    std::string m_LastLine;
    std::deque<UniqueEntry> m_UniqueEntries;
    std::unordered_map<std::string_view, size_t> m_KeyToId;
    std::vector<size_t> m_RetainedIds;
    std::deque<std::shared_ptr<Batch>> m_Pending;
    // Destroyed first: stop/join workers before their captures or Settings disappear.
    dispatch::DispatchPool m_Pool;
};

size_t WorkerCount(const Options& Settings)
{
    const size_t Requested = Settings.Threads ? Settings.Threads : std::max(1u, std::thread::hardware_concurrency());
    return std::min(Requested, MaximumWorkers);
}

bool Initialize(const Options& Settings, Statistics& Stats, std::string& Error)
{
    Stats = {};
    Error.clear();
    if (Settings.Min <= Settings.Max) return true;
    Error = "Minimum length must not exceed maximum length.";
    return false;
}
}

bool Filter(const std::string_view Input, const Options& Settings, std::ostream& Output,
    Statistics& Stats, std::string& Error, const Progress& Report)
{
    if (!Initialize(Settings, Stats, Error)) return false;
    // Do not start dozens of workers for a tiny mapped input.
    constexpr size_t WorkerThreshold = 65536;
    const size_t EstimatedBatches = Input.size() / WorkerThreshold + size_t(Input.size() % WorkerThreshold != 0);
    const size_t Workers = std::min(WorkerCount(Settings), std::max(size_t{1}, EstimatedBatches));
    Pipeline Work(Settings, Output, Stats, Error, Report, Input.size(), Workers);
    for (size_t Start = 0; Start < Input.size();)
    {
        size_t End = Start;
        size_t Lines = 0;
        while (End < Input.size() && End - Start < BatchBytes && Lines < BatchLines)
        {
            // Preserve LF-only parsing and never split a long or hex-encoded line.
            const size_t Newline = Input.find('\n', End);
            End = Newline == std::string_view::npos ? Input.size() : Newline + 1;
            ++Lines;
        }
        auto Chunk = std::make_shared<Batch>();
        Chunk->MappedBytes = Input.substr(Start, End - Start);
        Chunk->Bytes = End - Start;
        if (!Work.Submit(std::move(Chunk))) return false;
        Start = End;
    }
    return Work.Finish();
}

bool Filter(std::istream& Input, const Options& Settings, std::ostream& Output,
    Statistics& Stats, std::string& Error, const Progress& Report)
{
    if (!Initialize(Settings, Stats, Error)) return false;
    Pipeline Work(Settings, Output, Stats, Error, Report, 0, WorkerCount(Settings));
    bool Eof = false;
    while (!Eof)
    {
        auto Chunk = std::make_shared<Batch>();
        std::string Line;
        while (Chunk->Lines.size() < BatchLines && Chunk->Bytes < BatchBytes)
        {
            if (!std::getline(Input, Line))
            {
                if (Input.bad() || !Input.eof()) { Error = "Unable to read filter input."; return false; }
                Eof = true;
                break;
            }
            Chunk->Bytes += Line.size() + size_t(!Input.eof());
            Chunk->Lines.push_back(std::move(Line));
        }
        if (!Chunk->Lines.empty() && !Work.Submit(std::move(Chunk))) return false;
    }
    return Work.Finish();
}
}