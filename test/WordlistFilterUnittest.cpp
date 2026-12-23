#include <gtest/gtest.h>

#include <cstddef>
#include <ios>
#include <limits>
#include <mutex>
#include <sstream>
#include <streambuf>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "../src/WordlistFilter.hpp"

namespace
{
using WordListFilter::Options;
using WordListFilter::Statistics;

void ExpectStatistics(const Statistics& Actual, const Statistics& Expected)
{
    EXPECT_EQ(Actual.Count, Expected.Count);
    EXPECT_EQ(Actual.Small, Expected.Small);
    EXPECT_EQ(Actual.Large, Expected.Large);
    EXPECT_EQ(Actual.Stripped, Expected.Stripped);
    EXPECT_EQ(Actual.Whitespace, Expected.Whitespace);
    EXPECT_EQ(Actual.Nonprintable, Expected.Nonprintable);
    EXPECT_EQ(Actual.Emails, Expected.Emails);
    EXPECT_EQ(Actual.Hashes, Expected.Hashes);
    EXPECT_EQ(Actual.Unselected, Expected.Unselected);
    EXPECT_EQ(Actual.Lowered, Expected.Lowered);
    EXPECT_EQ(Actual.Unique, Expected.Unique);
    EXPECT_EQ(Actual.BelowCount, Expected.BelowCount);
    EXPECT_EQ(Actual.Written, Expected.Written);
}

// Each overload and worker count is checked against an independent oracle, not
// against another execution of the same implementation. Views preserve NULs.
void ExpectBothInputs(const std::string_view Input, Options Settings,
    const std::string_view ExpectedOutput, const Statistics& ExpectedStats)
{
    for (const size_t Threads : {size_t{1}, size_t{4}})
    {
        Settings.Threads = Threads;
        for (const bool Streaming : {false, true})
        {
            SCOPED_TRACE(::testing::Message() << "Threads=" << Threads
                << " Streaming=" << Streaming);
            std::ostringstream Output;
            Statistics Stats;
            std::string Error = "stale error";
            bool Success;
            if (Streaming)
            {
                std::istringstream Source{std::string(Input)};
                Success = WordListFilter::Filter(Source, Settings, Output, Stats, Error);
            }
            else
            {
                Success = WordListFilter::Filter(std::string_view(Input), Settings,
                    Output, Stats, Error);
            }
            ASSERT_TRUE(Success) << Error;
            EXPECT_TRUE(Error.empty());
            EXPECT_EQ(Output.str(), ExpectedOutput);
            ExpectStatistics(Stats, ExpectedStats);
        }
    }
}

class RejectWritesBuffer : public std::streambuf
{
protected:
    std::streamsize xsputn(const char*, std::streamsize) override { return 0; }
    int_type overflow(int_type) override { return traits_type::eof(); }
};

class RejectFlushBuffer : public std::stringbuf
{
protected:
    int sync() override { return -1; }
};
}

TEST(WordlistFilter, DefaultsAndAutomaticWorkers)
{
    const Options Settings;
    EXPECT_EQ(Settings.Min, 0u);
    EXPECT_EQ(Settings.Max, std::numeric_limits<size_t>::max());
    EXPECT_EQ(Settings.MinCount, 0u);
    EXPECT_EQ(Settings.Threads, 0u);
    EXPECT_FALSE(Settings.PrintableOnly);
    EXPECT_FALSE(Settings.ASCIIOnly);
    EXPECT_FALSE(Settings.StripEmails);
    EXPECT_FALSE(Settings.StripHashes);
    EXPECT_FALSE(Settings.Unique);
    EXPECT_FALSE(Settings.NoHexlify);
    EXPECT_FALSE(Settings.Strip);

    for (const bool Streaming : {false, true})
    {
        std::ostringstream Output;
        std::istringstream Input("\nword\nword\n");
        Statistics Stats;
        std::string Error;
        const bool Success = Streaming
            ? WordListFilter::Filter(Input, Settings, Output, Stats, Error)
            : WordListFilter::Filter(std::string_view("\nword\nword\n"), Settings,
                Output, Stats, Error);
        ASSERT_TRUE(Success) << Error;
        EXPECT_TRUE(Error.empty());
        EXPECT_EQ(Output.str(), "\nword\nword\n");
        Statistics Expected;
        Expected.Count = 3;
        Expected.Written = 3;
        ExpectStatistics(Stats, Expected);
    }
}

TEST(WordlistFilter, SplitsOnlyOnLFAndHandlesEmptyAndUnterminatedInputs)
{
    ExpectBothInputs("", {}, "", {});
    Statistics Expected;
    Expected.Count = 1;
    Expected.Written = 1;
    ExpectBothInputs("\n", {}, "\n", Expected);
    ExpectBothInputs("last", {}, "last\n", Expected);

    Expected.Count = 5;
    Expected.Written = 5;
    ExpectBothInputs("\nalpha\r\nbeta\rgamma\n\nlast\r", {},
        "\nalpha\r\nbeta\rgamma\n\nlast\r\n", Expected);
    Expected.Count = 2;
    Expected.Written = 2;
    ExpectBothInputs("$HEX[41]\r\n$HEX[41]\n", {}, "$HEX[41]\r\nA\n", Expected);
}

TEST(WordlistFilter, NormalizesOnlyValidHexAndLowersOnlyRetainedPayloads)
{
    std::string Input = "word\n$HEX[776F7264]\n$HEX[413A]\n$HEX[410062]\n"
        "$HEX[FF]\n$HEX[4120]\n$HEX[0]\n$HEX[zz]\n$hex[41]\n$HEX[]\n";
    Input += std::string("A\0b\n", 4);
    std::string ExpectedOutput = "word\nword\n$HEX[413a]\n$HEX[410062]\n"
        "$HEX[ff]\n$HEX[4120]\n$HEX[0]\n$HEX[zz]\n$hex[41]\n$HEX[]\n";
    ExpectedOutput += std::string("A\0b\n", 4);
    Statistics Expected;
    Expected.Count = 11;
    Expected.Lowered = 2;
    Expected.Written = 11;
    ExpectBothInputs(Input, {}, ExpectedOutput, Expected);

    Options Settings;
    Settings.NoHexlify = true;
    Expected.Lowered = 0;
    ExpectedOutput = "word\nword\nA:\n";
    ExpectedOutput += std::string("A\0b\n", 4);
    ExpectedOutput += "\xff\nA \n$HEX[0]\n$HEX[zz]\n$hex[41]\n$HEX[]\n";
    ExpectedOutput += std::string("A\0b\n", 4);
    ExpectBothInputs(Input, Settings, ExpectedOutput, Expected);

    Expected = {};
    Expected.Count = 1;
    Expected.Written = 1;
    // Embedded LF in decoded output is data, not a second input record.
    ExpectBothInputs("$HEX[610A0062]", Settings, std::string("a\n\0b\n", 5), Expected);
}

TEST(WordlistFilter, StripsPlainAndHexWhitespaceBeforeOtherFilters)
{
    Options Settings;
    Settings.Strip = true;
    Statistics Expected;
    Expected.Count = 10;
    Expected.Stripped = 7;
    Expected.Lowered = 1;
    Expected.Written = 7;
    ExpectBothInputs("\n \t\r\n$HEX[20090A0D]\n \tword\r \n"
        "$HEX[2009413A0D20]\n$HEX[200961620A]\nraw\r\n$HEX[00]\n"
        "$HEX[200009]\n$HEX[]\n", Settings,
        "word\n$HEX[413a]\nab\nraw\n$HEX[00]\n$HEX[00]\n$HEX[]\n", Expected);

    Settings.Min = 2;
    Settings.Max = 2;
    Expected = {};
    Expected.Count = 3;
    Expected.Stripped = 3;
    Expected.Small = 1;
    Expected.Large = 1;
    Expected.Written = 1;
    ExpectBothInputs(" a \n$HEX[20616209]\n abc\r\n", Settings, "ab\n", Expected);
}

TEST(WordlistFilter, RejectsLeadingOrTrailingWhitespaceInPlainAndHexWords)
{
    Options Settings;
    Settings.StripWhitespace = true;
    Statistics Expected;
    Expected.Count = 13;
    Expected.Whitespace = 8;
    Expected.Written = 5;
    ExpectBothInputs(" leading\ntrailing\t\ncrlf\r\n \n\ffeed\n"
        "$HEX[0A61]\n$HEX[620b]\n$HEX[20]\n"
        "\ntwo words\n$HEX[612062]\n$HEX[200]\nlast", Settings,
        "\ntwo words\na b\n$HEX[200]\nlast\n", Expected);

    Settings.Strip = true;
    Settings.NoHexlify = true;
    Expected = {};
    Expected.Count = 3;
    Expected.Whitespace = 2;
    Expected.Written = 1;
    ExpectBothInputs(" trim\n$HEX[780D]\n$HEX[610962]\n", Settings, "a\tb\n", Expected);
}

TEST(WordlistFilter, LengthLimitsUseDecodedBytesIncludingNULAndUTF8)
{
    Options Settings;
    Settings.Min = 2;
    Settings.Max = 2;
    Statistics Expected;
    Expected.Count = 9;
    Expected.Small = 3;
    Expected.Large = 3;
    Expected.Written = 3;
    ExpectBothInputs("\na\n$HEX[41]\nab\n$HEX[6100]\n\xc3\xa9\nabc\n"
        "$HEX[616263]\n$HEX[0]\n", Settings, "ab\n$HEX[6100]\n\xc3\xa9\n", Expected);

    // Length rejection takes precedence over printability and email/hash checks.
    Settings.Min = 1;
    Settings.Max = 1;
    Settings.PrintableOnly = true;
    Settings.StripEmails = true;
    Settings.StripHashes = true;
    Expected = {};
    Expected.Count = 4;
    Expected.Small = 1;
    Expected.Large = 3;
    ExpectBothInputs("\n$HEX[0000]\nab@example.com\n"
        "0123456789abcdef0123456789abcdef\n", Settings, "", Expected);
}

TEST(WordlistFilter, PrintableUTF8AndASCIICheckPlainAndDecodedBytes)
{
    const std::string Input = "ASCII\n$HEX[417E]\n\xc3\xa9\n$HEX[C3A9]\n\t\n"
        "$HEX[00]\n\xff\n$HEX[C0AF]\n$HEX[EDA080]\n";
    Options Settings;
    Settings.PrintableOnly = true;
    Statistics Expected;
    Expected.Count = 9;
    Expected.Nonprintable = 5;
    Expected.Written = 4;
    ExpectBothInputs(Input, Settings, "ASCII\nA~\n\xc3\xa9\n\xc3\xa9\n", Expected);

    Settings.PrintableOnly = false;
    Settings.ASCIIOnly = true;
    Expected.Nonprintable = 7;
    Expected.Written = 2;
    ExpectBothInputs(Input, Settings, "ASCII\nA~\n", Expected);
    Settings.PrintableOnly = true;
    ExpectBothInputs(Input, Settings, "ASCII\nA~\n", Expected);
}

TEST(WordlistFilter, EmailsDecodeButHashesCheckCurrentSpelling)
{
    const std::string Hash(32, 'a');
    std::string HexHash = "$HEX[";
    for (size_t i = 0; i < 32; ++i) HexHash += "61";
    HexHash += "]";
    const std::string Input = "ab@example.com\n$HEX[6162406578616d706c652e636f6d]\n"
        "a@example.com\n" + Hash + "\n" + HexHash + "\n" + Hash + "\r\n"
        "$6$salt$abcdefghijklmn\n " + Hash + " \n";
    Options Settings;
    Settings.StripEmails = true;
    Settings.StripHashes = true;
    Statistics Expected;
    Expected.Count = 8;
    Expected.Emails = 2;
    Expected.Hashes = 2;
    Expected.Written = 4;
    ExpectBothInputs(Input, Settings,
        "a@example.com\n" + Hash + "\n" + Hash + "\r\n " + Hash + " \n", Expected);

    // Trimming makes the two decorated plain hashes recognizable. The encoded
    // hash still survives: spelling is checked before printable hex is decoded.
    Settings.Strip = true;
    Expected.Stripped = 2;
    Expected.Hashes = 4;
    Expected.Written = 2;
    ExpectBothInputs(Input, Settings, "a@example.com\n" + Hash + "\n", Expected);
    Settings.NoHexlify = true;
    ExpectBothInputs(Input, Settings, "a@example.com\n" + Hash + "\n", Expected);
}

TEST(WordlistFilter, PositiveFiltersUseExistingChecksAndKeepAnyMatch)
{
    const std::string Hash(32, 'a');
    std::string HexHash = "$HEX[";
    for (size_t i = 0; i < 32; ++i) HexHash += "61";
    HexHash += "]";
    const std::string Input = "word\nab@example.com\n$HEX[6162406578616d706c652e636f6d]\n"
        + Hash + "\n" + HexHash + "\n leading\n$HEX[6109]\ntwo words\n";
    Options Settings;
    Settings.KeepEmails = true;
    Settings.KeepHashes = true;
    Statistics Expected;
    Expected.Count = 8;
    Expected.Unselected = 5;
    Expected.Written = 3;
    ExpectBothInputs(Input, Settings, "ab@example.com\nab@example.com\n" + Hash + "\n", Expected);

    Settings.StripEmails = true;
    Expected.Emails = 2;
    Expected.Written = 1;
    ExpectBothInputs(Input, Settings, Hash + "\n", Expected);

    Settings = {};
    Settings.KeepWhitespace = true;
    Settings.Strip = true;
    Expected = {};
    Expected.Count = 8;
    Expected.Stripped = 2;
    Expected.Unselected = 6;
    Expected.Written = 2;
    ExpectBothInputs(Input, Settings, "leading\na\n", Expected);
}

TEST(WordlistFilter, UniqueUsesAdjacentRetainedKeysAndSkipsLeadingEmptyKeys)
{
    Options Settings;
    Settings.Unique = true;
    Settings.StripEmails = true;
    Statistics Expected;
    Expected.Count = 10;
    Expected.Emails = 1;
    Expected.Unique = 5;
    Expected.Written = 4;
    ExpectBothInputs("\n\nA\n$HEX[41]\nab@example.com\nA\nB\nA\n\n\n", Settings,
        "A\nB\nA\n\n", Expected);
}

TEST(WordlistFilter, NoHexlifyDeduplicatesKeysRatherThanIdenticalEmittedBytes)
{
    const std::string Input = "$HEX[413A]\n$HEX[413a]\nA:\n$HEX[413a]\n"
        "$HEX[413a]\n$HEX[00]\n$HEX[00]\n";
    Options Settings;
    Settings.Unique = true;
    Statistics Expected;
    Expected.Count = 7;
    Expected.Lowered = 1;
    Expected.Unique = 3;
    Expected.Written = 4;
    ExpectBothInputs(Input, Settings, "$HEX[413a]\nA:\n$HEX[413a]\n$HEX[00]\n", Expected);

    Settings.NoHexlify = true;
    Expected.Lowered = 0;
    Expected.Unique = 2;
    Expected.Written = 5;
    std::string ExpectedOutput = "A:\nA:\nA:\nA:\n";
    ExpectedOutput += std::string("\0\n", 2);
    ExpectBothInputs(Input, Settings, ExpectedOutput, Expected);
}

TEST(WordlistFilter, OrderedUniquenessCrosses8192LineBatchesAndQueueWindows)
{
    std::string Input;
    std::string ExpectedOutput;
    // Twelve batches exceed the two-workers-per-window limit even with four
    // workers. Every boundary contains a retained duplicate after a rejected line.
    for (size_t Batch = 0; Batch < 12; ++Batch)
    {
        const std::string Word = "batch-" + std::to_string(Batch);
        ExpectedOutput += Word + "\n";
        if (Batch != 0) Input += "\n" + std::string("batch-") + std::to_string(Batch - 1) + "\n";
        const size_t Copies = Batch == 0 ? 8192 : 8190;
        for (size_t i = 0; i < Copies; ++i) Input += Word + "\n";
    }
    Options Settings;
    Settings.Min = 1;
    Settings.Unique = true;
    Statistics Expected;
    Expected.Count = 12 * 8192;
    Expected.Small = 11;
    Expected.Unique = Expected.Count - 11 - 12;
    Expected.Written = 12;
    ExpectBothInputs(Input, Settings, ExpectedOutput, Expected);
}

TEST(WordlistFilter, OrderedLongLinesAndDuplicatesCrossOneMiBByteBatches)
{
    constexpr size_t MiB = 1024 * 1024;
    // The expensive earliest hex decode is deliberately much larger than a
    // batch; later small batches may finish first. No timing assumptions/sleeps.
    const std::string LongWord(2 * MiB + 17, 'q');
    std::string LongHex = "$HEX[";
    LongHex.reserve(LongWord.size() * 2 + 6);
    for (size_t i = 0; i < LongWord.size(); ++i) LongHex += "71";
    LongHex += "]";
    const std::string Filler(4095, 'x');
    std::string Input = LongHex + "\n" + LongWord + "\n";
    for (size_t i = 0; i < 256; ++i) Input += Filler + "\n";
    Input += Filler + "\ntail\ntail";
    Options Settings;
    Settings.Unique = true;
    Statistics Expected;
    Expected.Count = 261;
    Expected.Unique = 258;
    Expected.Written = 3;
    ExpectBothInputs(Input, Settings, LongWord + "\n" + Filler + "\ntail\n", Expected);
}

TEST(WordlistFilter, ProgressRunsOnCallerWithOrderedSnapshotsAndExactFinalTotals)
{
    std::string Input;
    for (size_t i = 0; i < 8192; ++i) Input += "ok\n";
    Input += " \t\r\n a \n" + std::string(33, 'z') + "\n$HEX[0000]\nab@example.com\n"
        "0123456789abcdef0123456789abcdef\n$HEX[413A]\n$HEX[413a]\nok";
    Options Settings;
    Settings.Threads = 4;
    Settings.Min = 2;
    Settings.Max = 32;
    Settings.Strip = true;
    Settings.PrintableOnly = true;
    Settings.StripEmails = true;
    Settings.StripHashes = true;
    Settings.Unique = true;
    Statistics Expected;
    Expected.Count = 8201;
    Expected.Small = 1;
    Expected.Large = 1;
    Expected.Stripped = 2;
    Expected.Nonprintable = 1;
    Expected.Emails = 1;
    Expected.Hashes = 1;
    Expected.Lowered = 1;
    Expected.Unique = 8192;
    Expected.Written = 3;

    struct Snapshot
    {
        Statistics Stats;
        size_t Processed;
        size_t Total;
        std::thread::id Thread;
    };
    const auto Caller = std::this_thread::get_id();
    for (const bool Streaming : {false, true})
    {
        SCOPED_TRACE(::testing::Message() << "Streaming=" << Streaming);
        std::vector<Snapshot> Reports;
        std::mutex ReportsMutex;
        const WordListFilter::Progress Report = [&](const Statistics& Stats,
            const size_t Processed, const size_t Total)
        {
            // Synchronize storage so a thread-affinity regression is a test
            // failure rather than a data race inside the test itself.
            std::lock_guard<std::mutex> Lock(ReportsMutex);
            Reports.push_back({Stats, Processed, Total, std::this_thread::get_id()});
        };
        std::ostringstream Output;
        std::istringstream Source(Input);
        Statistics Stats;
        std::string Error;
        const bool Success = Streaming
            ? WordListFilter::Filter(Source, Settings, Output, Stats, Error, Report)
            : WordListFilter::Filter(std::string_view(Input), Settings, Output, Stats, Error, Report);
        ASSERT_TRUE(Success) << Error;
        EXPECT_TRUE(Error.empty());
        EXPECT_EQ(Output.str(), "ok\n$HEX[413a]\nok\n");
        ExpectStatistics(Stats, Expected);
        ASSERT_EQ(Reports.size(), 3u); // Two batches, then successful final flush.
        Statistics First;
        First.Count = 8192;
        First.Unique = 8191;
        First.Written = 1;
        ExpectStatistics(Reports.front().Stats, First);
        EXPECT_EQ(Reports.front().Processed, 8192u * 3);
        size_t PreviousBytes = 0;
        size_t PreviousCount = 0;
        for (const auto& Entry : Reports)
        {
            EXPECT_EQ(Entry.Thread, Caller);
            EXPECT_EQ(Entry.Total, Streaming ? 0u : Input.size());
            EXPECT_GE(Entry.Processed, PreviousBytes);
            EXPECT_LE(Entry.Processed, Input.size());
            EXPECT_GE(Entry.Stats.Count, PreviousCount);
            PreviousBytes = Entry.Processed;
            PreviousCount = Entry.Stats.Count;
        }
        for (size_t i = 1; i < Reports.size(); ++i)
        {
            ExpectStatistics(Reports[i].Stats, Expected);
            EXPECT_EQ(Reports[i].Processed, Input.size());
        }
    }
}

TEST(WordlistFilter, EmptyInputStillReportsSuccessfulFinalProgress)
{
    for (const bool Streaming : {false, true})
    {
        Options Settings;
        Settings.Threads = 1;
        std::ostringstream Output;
        std::istringstream Source;
        Statistics Stats;
        std::string Error;
        size_t Calls = 0;
        const auto Caller = std::this_thread::get_id();
        const WordListFilter::Progress Report = [&](const Statistics& Current,
            const size_t Processed, const size_t Total)
        {
            ++Calls;
            EXPECT_EQ(std::this_thread::get_id(), Caller);
            ExpectStatistics(Current, {});
            EXPECT_EQ(Processed, 0u);
            EXPECT_EQ(Total, 0u);
        };
        const bool Success = Streaming
            ? WordListFilter::Filter(Source, Settings, Output, Stats, Error, Report)
            : WordListFilter::Filter(std::string_view{}, Settings, Output, Stats, Error, Report);
        ASSERT_TRUE(Success) << Error;
        EXPECT_TRUE(Error.empty());
        EXPECT_TRUE(Output.str().empty());
        ExpectStatistics(Stats, {});
        EXPECT_EQ(Calls, 1u);
    }
}

TEST(WordlistFilter, UnreadableStreamsReturnErrorAndResetStatistics)
{
    for (const auto State : {std::ios::badbit, std::ios::failbit})
    {
        std::istringstream Input("keep\n");
        Input.setstate(State);
        Options Settings;
        Settings.Threads = 1;
        std::ostringstream Output;
        Statistics Stats{9, 9, 9, 9, 9, 9, 9, 9, 9, 9};
        std::string Error = "stale";
        size_t Calls = 0;
        EXPECT_FALSE(WordListFilter::Filter(Input, Settings, Output, Stats, Error,
            [&](const Statistics&, size_t, size_t) { ++Calls; }));
        EXPECT_EQ(Error, "Unable to read filter input.");
        EXPECT_TRUE(Output.str().empty());
        ExpectStatistics(Stats, {});
        EXPECT_EQ(Calls, 0u);
    }
}

TEST(WordlistFilter, FailedWritesAndFailedFinalFlushAreReportedByBothOverloads)
{
    for (const bool Streaming : {false, true})
    {
        for (const bool FailFlush : {false, true})
        {
            SCOPED_TRACE(::testing::Message() << "Streaming=" << Streaming
                << " FailFlush=" << FailFlush);
            RejectWritesBuffer WriteBuffer;
            RejectFlushBuffer FlushBuffer;
            std::ostream Output(FailFlush
                ? static_cast<std::streambuf*>(&FlushBuffer)
                : static_cast<std::streambuf*>(&WriteBuffer));
            std::istringstream Source("keep\n");
            Options Settings;
            Settings.Threads = 1;
            Statistics Stats;
            std::string Error;
            const bool Success = Streaming
                ? WordListFilter::Filter(Source, Settings, Output, Stats, Error)
                : WordListFilter::Filter(std::string_view("keep\n"), Settings, Output, Stats, Error);
            EXPECT_FALSE(Success);
            EXPECT_FALSE(Output.good());
            EXPECT_EQ(Error, FailFlush ? "Unable to flush filter output."
                : "Unable to write filter output.");
            // Written counts accepted candidates, not bytes successfully flushed.
            Statistics Expected;
            Expected.Count = 1;
            Expected.Written = 1;
            ExpectStatistics(Stats, Expected);
            if (FailFlush) EXPECT_EQ(FlushBuffer.str(), "keep\n");
        }
    }
}

TEST(WordlistFilter, InvalidLengthRangeFailsBeforeReadingWritingOrReporting)
{
    for (const bool Streaming : {false, true})
    {
        Options Settings;
        Settings.Min = 3;
        Settings.Max = 2;
        std::istringstream Source("keep\n");
        std::ostringstream Output;
        Output << "sentinel";
        Statistics Stats{9, 9, 9, 9, 9, 9, 9, 9, 9, 9};
        std::string Error = "stale";
        size_t Calls = 0;
        const WordListFilter::Progress Report = [&](const Statistics&, size_t, size_t) { ++Calls; };
        const bool Success = Streaming
            ? WordListFilter::Filter(Source, Settings, Output, Stats, Error, Report)
            : WordListFilter::Filter(std::string_view("keep\n"), Settings, Output, Stats, Error, Report);
        EXPECT_FALSE(Success);
        EXPECT_EQ(Error, "Minimum length must not exceed maximum length.");
        EXPECT_EQ(Output.str(), "sentinel");
        EXPECT_EQ(Source.peek(), 'k');
        EXPECT_EQ(Calls, 0u);
        ExpectStatistics(Stats, {});
    }
}

TEST(WordlistFilter, CountFilterRetainsRowsAppearingMoreThanThreshold)
{
    // "a" appears 3 times (including hex-normalized "$HEX[61]"), "b" appears 2 times, "c" appears 1 time.
    const std::string Input = "a\nb\n$HEX[61]\nc\nb\na\n";
    {
        Options Settings;
        Settings.MinCount = 1; // Strictly more than 1 -> 2+ occurrences.
        Statistics Expected;
        Expected.Count = 6;
        Expected.BelowCount = 1;
        Expected.Written = 5;
        ExpectBothInputs(Input, Settings, "a\nb\na\nb\na\n", Expected);
    }
    {
        Options Settings;
        Settings.MinCount = 2; // Strictly more than 2 -> 3+ occurrences.
        Statistics Expected;
        Expected.Count = 6;
        Expected.BelowCount = 3;
        Expected.Written = 3;
        ExpectBothInputs(Input, Settings, "a\na\na\n", Expected);
    }
    {
        // Combined with --unique on sorted/adjacent duplicates: counts all occurrences first,
        // then removes adjacent duplicates among retained rows.
        Options Settings;
        Settings.MinCount = 1;
        Settings.Unique = true;
        Statistics Expected;
        Expected.Count = 6;
        Expected.BelowCount = 1;
        Expected.Unique = 3;
        Expected.Written = 2;
        ExpectBothInputs("a\na\na\nb\nc\nc\n", Settings, "a\nc\n", Expected);
    }
    {
        // Combined with --no-hexlify and embedded NUL bytes.
        const std::string HexInput = "$HEX[413a]\n$HEX[413a]\n$HEX[413A]\n";
        Options Settings;
        Settings.MinCount = 1;
        Settings.NoHexlify = true;
        Statistics Expected;
        Expected.Count = 3;
        Expected.BelowCount = 1;
        Expected.Written = 2;
        ExpectBothInputs(HexInput, Settings, "A:\nA:\n", Expected);
    }
}