#include "Wordlist.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

#include "DispatchPool.hpp"
#include "LineReader.hpp"
#include "MappedWord.hpp"
#include "UnsafeBuffer.hpp"
#include "Util.hpp"

namespace Wordlist
{
namespace
{

struct Task
{
    std::string_view Bytes;
    size_t File;
};

struct Record
{
    // Used only by lower/upper/title/clean, which create transformed words.
    std::string Word;
    size_t TaskIndex;
    size_t CandidateIndex;

    bool Before(const Record& Other) const
    {
        return TaskIndex < Other.TaskIndex || (TaskIndex == Other.TaskIndex && CandidateIndex < Other.CandidateIndex);
    }
};

struct Partition
{
    std::mutex Mutex;
    std::vector<Record> Records;
};

using detail::MappedWord;

struct ViewRecord
{
    MappedWord Word;
    size_t File;
};

struct ViewPartition
{
    // A count pass followed by exact allocation avoids vector capacity doubling
    // and transfer copies at the sizes these mmap indexes can reach.
    std::atomic<size_t> Count{0};
    std::atomic<size_t> Next{0};
    std::vector<ViewRecord> Records;
    std::vector<MappedWord> Words;
    // Bits mark excluded words during subtraction, then already-emitted words
    // during writing. Atomic updates are needed only in the subtraction phase.
    std::vector<uint64_t> Unavailable;
    size_t Survivors = 0;
};

static_assert(sizeof(MappedWord) == sizeof(std::string_view));

template <typename Visitor>
void ForEachLine(const Task& Input, const bool IncludeComments, const Visitor& Visit)
{
    size_t Start = 0;
    while (Start < Input.Bytes.size())
    {
        const size_t End = Input.Bytes.find_first_of("\r\n", Start);
        const auto Line = Input.Bytes.substr(Start,
            End == std::string_view::npos ? End : End - Start);
        if (IncludeComments || !Line.starts_with('#')) Visit(Line);
        if (End == std::string_view::npos) break;
        Start = End + 1;
        if (Input.Bytes[End] == '\r' && Start < Input.Bytes.size() && Input.Bytes[Start] == '\n') ++Start;
    }
}

template <typename Function>
bool Parallel(dispatch::DispatchPool& Pool, const size_t Count, const size_t Threads, const Function& Work,
    const std::function<void(size_t)>& Report = {})
{
    std::atomic<size_t> Next = 0;
    std::mutex ProgressMutex;
    std::condition_variable ProgressChanged;
    size_t Completed = 0;
    if (Report) Report(0);
    const auto Worker = [&]
    {
        for (;;)
        {
            const size_t Index = Next.fetch_add(1, std::memory_order_relaxed);
            if (Index >= Count) break;
            Work(Index);
            if (Report)
            {
                {
                    std::lock_guard Lock(ProgressMutex);
                    ++Completed;
                }
                ProgressChanged.notify_one();
            }
        }
    };
    const size_t WorkerCount = std::min(Count, Threads);
    // Queue worker loops, not individual words/chunks, to retain dynamic balancing.
    for (size_t i = 0; i < WorkerCount; ++i)
    {
        if (!Pool.TryPostTask(Worker))
        {
            Pool.Stop();
            Pool.Wait();
            return false;
        }
    }
    if (Report && Count != 0)
    {
        std::unique_lock Lock(ProgressMutex);
        size_t LastReported = 0;
        while (Completed < Count)
        {
            // Keep terminal callbacks off workers and outside the progress lock.
            ProgressChanged.wait_for(Lock, std::chrono::milliseconds(200), [&] { return Completed == Count; });
            const size_t Snapshot = Completed;
            Lock.unlock();
            Report(Snapshot);
            LastReported = Snapshot;
            Lock.lock();
        }
        // Tasks may have finished before the caller entered this loop.
        if (LastReported != Count)
        {
            Lock.unlock();
            Report(Count);
        }
    }
    // Fence all captures before Next and the caller's Work temporary are destroyed.
    if (Pool.WaitIdle()) return true;
    Pool.Stop();
    Pool.Wait();
    return false;
}

std::vector<std::string> SplitVariants(std::vector<std::string> Words, const char Separator)
{
    std::vector<std::string> Result;
    for (auto& Word : Words)
    {
        if (Word.find(Separator) == std::string::npos)
        {
            Result.push_back(std::move(Word));
            continue;
        }
        Result.push_back(Util::RemoveCharacter(Word, Separator));
        // Split without copying tokens; retain owned results before Word is destroyed.
        for (const std::string_view Field : Util::Split(Word, Separator))
        {
            Result.emplace_back(Field);
        }
    }
    return Result;
}

std::vector<std::string> Transform(const std::string_view Input, const Operation Action)
{
    std::string Word;
    if (Action == Operation::Lower || Action == Operation::Clean) Word = Util::ToLower(Input);
    else if (Action == Operation::Upper) Word = Util::ToUpper(Input);
    else if (Action == Operation::Title) Word = Util::ToTitle(Input);
    else Word = Input;
    if (Action == Operation::Clean && Word.ends_with("'s"))
    {
        Word.resize(Word.size() - 2);
        Word.push_back('s');
    }
    std::vector<std::string> Words;
    Words.push_back(std::move(Word));
    if (Action == Operation::Clean)
    {
        // TODO(ICU): Add Unicode lowercase and transliterated variants here.
        // Non-ASCII bytes are currently preserved, not decoded or transliterated.
        Words = SplitVariants(std::move(Words), '-');
        Words = SplitVariants(std::move(Words), ' ');
        // Preserve the script's ^[^a-z]$ behavior: only single invalid characters.
        std::erase_if(Words, [](const auto& W)
        {
            return W.empty() || (W.size() == 1 && !Util::IsLower(W.front()));
        });
    }
    return Words;
}

void ReadTask(const Task& Input, size_t TaskIndex, const Options& Settings,
    std::span<const std::unique_ptr<Partition>> Partitions)
{
    // Worker-local batches bound staging memory. Only transfers take a partition lock;
    // no worker mutates another worker's words, and reduction begins after a barrier.
    std::vector<std::vector<Record>> Batches(Partitions.size());
    size_t Pending = 0;
    const auto Flush = [&]
    {
        for (size_t i = 0; i < Batches.size(); ++i)
        {
            auto& Batch = Batches[i];
            if (Batch.empty()) continue;
            auto& Destination = *Partitions[i];
            std::lock_guard Lock(Destination.Mutex);
            Destination.Records.insert(Destination.Records.end(),
                std::make_move_iterator(Batch.begin()), std::make_move_iterator(Batch.end()));
            Batch.clear();
        }
        Pending = 0;
    };
    size_t CandidateIndex = 0;
    ForEachLine(Input, Settings.IncludeComments, [&](const std::string_view Line)
    {
        // UnHexlify preserves malformed wrappers and literal empty $HEX[].
        auto Words = Transform(Util::UnHexlify(Line), Settings.Action);
        for (auto& Word : Words)
        {
            const size_t Bucket = std::hash<std::string_view>{}(Word) % Partitions.size();
            Batches[Bucket].push_back({std::move(Word), TaskIndex, CandidateIndex++});
            if (++Pending >= 4096) Flush();
        }
    });
    Flush();
}

void Reduce(Partition& Bucket)
{
    auto& Records = Bucket.Records;
    std::sort(Records.begin(), Records.end(), [](const auto& Left, const auto& Right)
    {
        return Left.Word < Right.Word || (Left.Word == Right.Word && Left.Before(Right));
    });
    // Equal words are ordered by source position: unique keeps the earliest
    // candidate and compacts owned records in place.
    Records.erase(std::unique(Records.begin(), Records.end(), [](const auto& Left, const auto& Right)
    {
        return Left.Word == Right.Word;
    }), Records.end());
    std::sort(Records.begin(), Records.end(), [](const auto& Left, const auto& Right) { return Left.Before(Right); });
}

// Shared output mechanics only; callers still choose their own emission order.
class BufferedWordWriter
{
public:
    BufferedWordWriter(std::ostream& Output, std::string& Error, const Progress& Report, const size_t Total)
        : m_Output(Output), m_Error(Error), m_Report(Report), m_Total(Total)
    {
        m_Buffer.reserve(BufferBytes);
        if (m_Report) m_Report({Stage::Writing, 0, m_Total});
    }

    bool WriteWord(const std::string_view Word)
    {
        const std::string Escaped = Util::Hexlify(Word);
        std::string_view Bytes = Escaped;
        while (!Bytes.empty())
        {
            const size_t Count = std::min(Bytes.size(), BufferBytes - m_Buffer.size());
            m_Buffer.append(Bytes.substr(0, Count));
            Bytes.remove_prefix(Count);
            if (m_Buffer.size() == BufferBytes && !Flush()) return false;
        }
        m_Buffer.push_back('\n');
        if (m_Buffer.size() == BufferBytes && !Flush()) return false;
        ++m_Written;
        if (m_Report && m_Written % 16384 == 0 && m_Written < m_Total)
            m_Report({Stage::Writing, m_Written, m_Total});
        return true;
    }

    size_t Written() const { return m_Written; }

    bool Finish()
    {
        if (!Flush()) return false;
        m_Output.flush();
        if (!m_Output.good())
        {
            m_Error = "Unable to flush wordlist output.";
            return false;
        }
        if (m_Report) m_Report({Stage::Writing, m_Written, m_Total});
        return true;
    }

private:
    bool Flush()
    {
        m_Output.write(m_Buffer.data(), static_cast<std::streamsize>(m_Buffer.size()));
        m_Buffer.clear();
        if (m_Output.good()) return true;
        m_Error = "Unable to write wordlist output.";
        return false;
    }

    static constexpr size_t BufferBytes = 65536;
    std::ostream& m_Output;
    std::string& m_Error;
    const Progress& m_Report;
    const size_t m_Total;
    size_t m_Written = 0;
    std::string m_Buffer;
};

bool Write(std::span<const std::unique_ptr<Partition>> Partitions,
    std::ostream& Output, std::string& Error, const Progress& Report)
{
    struct Cursor { size_t Partition; size_t Index; };
    const auto Later = [&](const Cursor& Left, const Cursor& Right)
    {
        return Partitions[Right.Partition]->Records[Right.Index].Before(
            Partitions[Left.Partition]->Records[Left.Index]);
    };
    std::priority_queue<Cursor, std::vector<Cursor>, decltype(Later)> Heap(Later);
    size_t Total = 0;
    for (size_t i = 0; i < Partitions.size(); ++i)
    {
        Total += Partitions[i]->Records.size();
        if (!Partitions[i]->Records.empty()) Heap.push({i, 0});
    }
    BufferedWordWriter Writer(Output, Error, Report, Total);
    while (!Heap.empty())
    {
        auto Position = Heap.top();
        Heap.pop();
        const auto& Words = Partitions[Position.Partition]->Records;
        if (!Writer.WriteWord(Words[Position.Index].Word)) return false;
        if (++Position.Index < Words.size()) Heap.push(Position);
    }
    return Writer.Finish();
}

bool WriteViews(std::span<const std::unique_ptr<ViewPartition>> Partitions,
    std::ostream& Output, std::string& Error, const Progress& Report,
    std::span<const Task> SourceTasks, bool Difference, bool IncludeComments)
{
    size_t Total = 0;
    for (size_t i = 0; i < Partitions.size(); ++i)
    {
        Total += Partitions[i]->Survivors;
    }
    BufferedWordWriter Writer(Output, Error, Report, Total);
    bool Success = true;
    // Visit source mappings in CLI order. Logical indexes remain sorted for
    // lookup; bitmap bits suppress later occurrences without an ordering array.
    for (const auto& Input : SourceTasks)
    {
        if (Writer.Written() == Total) break;
        ForEachLine(Input, IncludeComments, [&](std::string_view Line) {
            if (!Success || Writer.Written() == Total) return;
            MappedWord Word(Line);
            auto& Partition = *Partitions[Word.Hash() % Partitions.size()];
            size_t Position;
            if (Difference)
            {
                const auto Found = std::lower_bound(Partition.Words.begin(), Partition.Words.end(), Word,
                    [](const auto& Left, const auto& Right) { return Left.Less(Right); });
                if (Found == Partition.Words.end() || !Found->Equal(Word)) return;
                Position = static_cast<size_t>(Found - Partition.Words.begin());
            }
            else
            {
                const auto Found = std::lower_bound(Partition.Records.begin(), Partition.Records.end(), Word,
                    [](const auto& Record, const auto& Key) { return Record.Word.Less(Key); });
                if (Found == Partition.Records.end() || !Found->Word.Equal(Word)) return;
                Position = static_cast<size_t>(Found - Partition.Records.begin());
            }
            auto& Bits = Partition.Unavailable[Position / 64];
            const uint64_t Mask = UINT64_C(1) << (Position % 64);
            if ((Bits & Mask) != 0) return;
            Bits |= Mask;
            // Decode only this retained word, never the index, and only one layer.
            Success = Word.IsHex() ? Writer.WriteWord(Util::UnHexlify(Word.Raw())) : Writer.WriteWord(Word.Raw());
        });
        if (!Success) return false;
    }
    return Writer.Finish();
}

void IndexBase(ViewPartition& Partition)
{
    auto& Words = Partition.Words;
    std::sort(Words.begin(), Words.end(), [](const auto& Left, const auto& Right) { return Left.Less(Right); });
    Words.erase(std::unique(Words.begin(), Words.end(), [](const auto& Left, const auto& Right)
    {
        return Left.Equal(Right);
    }), Words.end());
    Partition.Unavailable.assign(Words.size() / 64 + size_t(Words.size() % 64 != 0), 0);
}

void SubtractTask(const Task& Input, const bool IncludeComments,
    std::span<const std::unique_ptr<ViewPartition>> Partitions)
{
    ForEachLine(Input, IncludeComments, [&](const std::string_view Line)
    {
        const MappedWord Word(Line);
        auto& Partition = *Partitions[Word.Hash() % Partitions.size()];
        const auto Found = std::lower_bound(Partition.Words.begin(), Partition.Words.end(), Word,
            [](const auto& Left, const auto& Right) { return Left.Less(Right); });
        if (Found == Partition.Words.end() || !Found->Equal(Word)) return;
        const size_t Position = static_cast<size_t>(Found - Partition.Words.begin());
        std::atomic_ref<uint64_t>(Partition.Unavailable[Position / 64]).fetch_or(
            UINT64_C(1) << (Position % 64), std::memory_order_relaxed);
    });
}

void CountSurvivors(ViewPartition& Partition)
{
    Partition.Survivors = Partition.Words.size();
    for (const uint64_t Bits : Partition.Unavailable)
        Partition.Survivors -= static_cast<size_t>(std::popcount(Bits));
    // Keep the logical index and exclusion bits for source-order writing.
}

void ReduceMembership(ViewPartition& Partition, const Operation Action, const size_t FileCount)
{
    auto& Records = Partition.Records;
    std::sort(Records.begin(), Records.end(), [](const auto& Left, const auto& Right)
    {
        const int Comparison = Left.Word.Compare(Right.Word);
        return Comparison < 0 || (Comparison == 0 && Left.File < Right.File);
    });
    // Compact directly in the original index: no second output index.
    size_t Kept = 0;
    for (size_t Start = 0; Start < Records.size();)
    {
        size_t End = Start + 1;
        size_t Membership = 1;
        while (End < Records.size() && Records[End].Word.Equal(Records[Start].Word))
        {
            if (Records[End].File != Records[End - 1].File) ++Membership;
            ++End;
        }
        const bool Retain = Action == Operation::Intersection ? Membership == FileCount
            : Action == Operation::SymmetricDifference ? Membership % 2 == 1 : true;
        if (Retain) Records[Kept++] = Records[Start];
        Start = End;
    }
    Records.resize(Kept);
    Partition.Survivors = Records.size();
    Partition.Unavailable.assign(Records.size() / 64 + size_t(Records.size() % 64 != 0), 0);
}

bool ProcessViews(std::span<const Task> Tasks, size_t FileCount, const Options& Settings,
    size_t Threads, std::ostream& Output, std::string& Error, const Progress& Report)
{
    const bool Difference = Settings.Action == Operation::Difference;
    const size_t PartitionCount = std::min(size_t{256}, std::min(Threads, size_t{64}) * 4);
    std::vector<std::unique_ptr<ViewPartition>> Partitions;
    for (size_t i = 0; i < PartitionCount; ++i) Partitions.push_back(std::make_unique<ViewPartition>());
    const size_t Workers = std::min(Threads, std::max(Tasks.size(), PartitionCount));
    dispatch::DispatchPool Pool("wordlist-views", Workers);
    const auto Phase = [&](Stage Stage, size_t Count, const auto& Work, size_t Offset = 0, size_t Total = 0) {
        std::function<void(size_t)> Update;
        if (Report) Update = [&, Stage, Count, Offset, Total](size_t Completed) {
            Report({Stage, Offset + Completed, Total ? Total : Count});
        };
        if (Parallel(Pool, Count, Workers, Work, Update)) return true;
        Error = "Unable to dispatch mapped wordlist processing.";
        return false;
    };

    // Tasks are grouped in file order. Difference indexes only the first file;
    // the remaining span is scanned without retaining words or copying tasks.
    const size_t InputCount = Difference ? static_cast<size_t>(std::find_if(Tasks.begin(), Tasks.end(),
        [](const Task& Input) { return Input.File != 0; }) - Tasks.begin()) : Tasks.size();
    const auto InputTasks = Tasks.first(InputCount);
    const auto SubtractTasks = Tasks.subspan(InputCount);
    const size_t ReadingTotal = InputTasks.size() * 2;
    if (!Phase(Stage::Reading, InputTasks.size(), [&](size_t Index) {
        ForEachLine(InputTasks[Index], Settings.IncludeComments, [&](std::string_view Line) {
            const MappedWord Word(Line);
            Partitions[Word.Hash() % PartitionCount]->Count.fetch_add(1, std::memory_order_relaxed);
        });
    }, 0, ReadingTotal)) return false;
    for (auto& Partition : Partitions)
    {
        const size_t Count = Partition->Count.load(std::memory_order_relaxed);
        if (Difference) Partition->Words.resize(Count);
        else Partition->Records.resize(Count);
    }
    if (!Phase(Stage::Reading, InputTasks.size(), [&](size_t Index) {
        const auto& Input = InputTasks[Index];
        ForEachLine(Input, Settings.IncludeComments, [&](std::string_view Line) {
            const MappedWord Word(Line);
            auto& Partition = *Partitions[Word.Hash() % PartitionCount];
            const size_t Position = Partition.Next.fetch_add(1, std::memory_order_relaxed);
            if (Difference) Partition.Words[Position] = Word;
            else Partition.Records[Position] = {Word, Input.File};
        });
    }, InputTasks.size(), ReadingTotal)) return false;

    if (Difference)
    {
        if (!Phase(Stage::Indexing, PartitionCount, [&](size_t Index) {
            IndexBase(*Partitions[Index]);
        })) return false;
        if (!Phase(Stage::Subtracting, SubtractTasks.size(), [&](size_t Index) {
            SubtractTask(SubtractTasks[Index], Settings.IncludeComments, Partitions);
        })) return false;
    }

    if (!Phase(Stage::Reducing, PartitionCount, [&](size_t Index) {
        if (Difference) CountSurvivors(*Partitions[Index]);
        else ReduceMembership(*Partitions[Index], Settings.Action, FileCount);
    })) return false;
    Pool.Drain();
    if (!Pool.Wait()) { Error = "Unable to join mapped wordlist workers."; return false; }
    return WriteViews(Partitions, Output, Error, Report, InputTasks, Difference, Settings.IncludeComments);
}

}

std::optional<Operation> ParseOperation(const std::string_view Name)
{
    if (Name == "union") return Operation::Union;
    if (Name == "difference") return Operation::Difference;
    if (Name == "intersection") return Operation::Intersection;
    if (Name == "symmetric-difference") return Operation::SymmetricDifference;
    if (Name == "lower") return Operation::Lower;
    if (Name == "upper") return Operation::Upper;
    if (Name == "title") return Operation::Title;
    if (Name == "clean") return Operation::Clean;
    return std::nullopt;
}

bool Process(const std::span<const std::filesystem::path> Files,
    const Options& Settings, std::ostream& Output, std::string& Error, const Progress& Report)
{
    Error.clear();
    if (Files.empty())
    {
        Error = "At least one input file is required.";
        return false;
    }
    const size_t Threads = Settings.Threads == 0
        ? std::max(1u, std::thread::hardware_concurrency()) : Settings.Threads;
    std::vector<std::unique_ptr<MmapLineReader>> Mappings;
    std::vector<Task> Tasks;
    if (Report) Report({Stage::Mapping, 0, Files.size()});
    for (size_t File = 0; File < Files.size(); ++File)
    {
        auto Mapping = std::make_unique<MmapLineReader>();
        if (!Mapping->SetInputFile(Files[File].string()))
        {
            Error = "Unable to map regular input file: " + Files[File].string();
            return false;
        }
        const auto Bytes = Mapping->View();
        const size_t ChunkSize = std::clamp(Bytes.size() / Threads, size_t{65536}, size_t{4 * 1024 * 1024});
        for (size_t Start = 0; Start < Bytes.size();)
        {
            size_t End = Start + std::min(ChunkSize, Bytes.size() - Start);
            if (End < Bytes.size())
            {
                // Align on either newline form, without splitting CRLF. Ranges are
                // disjoint, including very long lines and an unterminated last line.
                End = Bytes.find_first_of("\r\n", End);
                if (End == std::string_view::npos) End = Bytes.size();
                else
                {
                    const char Newline = Bytes[End++];
                    if (Newline == '\r' && End < Bytes.size() && Bytes[End] == '\n') ++End;
                }
            }
            Tasks.push_back({Bytes.substr(Start, End - Start), File});
            Start = End;
        }
        Mappings.push_back(std::move(Mapping));
        if (Report) Report({Stage::Mapping, File + 1, Files.size()});
    }
    if (Settings.Action == Operation::Union || Settings.Action == Operation::Difference
        || Settings.Action == Operation::Intersection || Settings.Action == Operation::SymmetricDifference)
    {
        // All set records borrow input bytes, including hex wrappers. Keep every
        // mapping alive through comparison, final sorting, and streamed output.
        return ProcessViews(Tasks, Files.size(), Settings, Threads, Output, Error, Report);
    }
    const size_t PartitionCount = std::min(size_t{256}, std::min(Threads, size_t{64}) * 4);
    std::vector<std::unique_ptr<Partition>> Partitions;
    for (size_t i = 0; i < PartitionCount; ++i) Partitions.push_back(std::make_unique<Partition>());
    // One unregistered pool per invocation: avoid global names and reuse threads
    // across reading and reduction. Do not spawn more workers than either phase can use.
    const size_t WorkerCount = std::min(Threads, std::max(Tasks.size(), Partitions.size()));
    dispatch::DispatchPool Pool("wordlist", WorkerCount);
    std::function<void(size_t)> ReadingProgress;
    std::function<void(size_t)> ReducingProgress;
    if (Report)
    {
        ReadingProgress = [&](size_t Completed) { Report({Stage::Reading, Completed, Tasks.size()}); };
        ReducingProgress = [&](size_t Completed) { Report({Stage::Reducing, Completed, Partitions.size()}); };
    }
    if (!Parallel(Pool, Tasks.size(), WorkerCount,
        [&](size_t Index) { ReadTask(Tasks[Index], Index, Settings, Partitions); }, ReadingProgress))
    {
        Error = "Unable to dispatch wordlist input processing.";
        return false;
    }
    // Views are no longer needed: all records own their decoded/transformed bytes.
    Mappings.clear();
    if (!Parallel(Pool, Partitions.size(), WorkerCount,
        [&](size_t Index) { Reduce(*Partitions[Index]); }, ReducingProgress))
    {
        Error = "Unable to dispatch wordlist reduction.";
        return false;
    }
    Pool.Drain();
    if (!Pool.Wait())
    {
        Error = "Unable to join wordlist workers.";
        return false;
    }
    return Write(Partitions, Output, Error, Report);
}

}