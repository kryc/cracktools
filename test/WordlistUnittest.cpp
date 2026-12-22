#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <mutex>
#include <set>
#include <sstream>
#include <streambuf>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "DispatchQueue.hpp"
#include "UnsafeBuffer.hpp"
#include "Util.hpp"
#include "Wordlist.hpp"

namespace
{
class RecordingOutputBuffer : public std::streambuf
{
public:
    std::string Contents;
    std::vector<size_t> WriteSizes;
    bool FailWrite = false;
    bool FailFlush = false;

protected:
    std::streamsize xsputn(const char* Data, const std::streamsize Count) override
    {
        const size_t Size = static_cast<size_t>(Count);
        WriteSizes.push_back(Size);
        if (FailWrite) return 0;
        // The streambuf contract provides Count readable bytes.
        Contents.append(cracktools::AsStringView(cracktools::UnsafeSpan(Data, Size)));
        return Count;
    }

    int sync() override { return FailFlush ? -1 : 0; }
};

class WordlistTest : public testing::Test
{
protected:
    void SetUp() override
    {
        static std::atomic<size_t> Next = 0;
        Directory = std::filesystem::temp_directory_path()
            / ("cracktools-wordlist-" + std::to_string(getpid()) + "-" + std::to_string(Next++));
        std::error_code Error;
        ASSERT_TRUE(std::filesystem::create_directory(Directory, Error));
        ASSERT_FALSE(Error);
    }

    void TearDown() override
    {
        std::error_code Error;
        std::filesystem::remove_all(Directory, Error);
    }

    void Add(const std::string& Contents)
    {
        const auto Path = Directory / std::to_string(Files.size());
        std::ofstream Output(Path, std::ios::binary);
        Output << Contents;
        Output.close();
        ASSERT_TRUE(Output.good());
        Files.push_back(Path);
    }

    std::string Run(const Wordlist::Operation Action, const size_t Threads = 4,
        const bool IncludeComments = false)
    {
        std::ostringstream Output;
        std::string Error;
        EXPECT_TRUE(Wordlist::Process(Files, {Action, Threads, IncludeComments}, Output, Error)) << Error;
        EXPECT_TRUE(Error.empty());
        return Output.str();
    }

    std::filesystem::path Directory;
    std::vector<std::filesystem::path> Files;
};
}

TEST_F(WordlistTest, SetOperationsCountDistinctFilesNotDuplicateLines)
{
    Add("a\nb\nb\nc\n$HEX[61]\n");
    Add("b\nc\nd\nd\n");
    Add("c\ne\ne\n");
    for (const size_t Threads : {size_t{1}, size_t{4}, size_t{0}})
    {
        EXPECT_EQ(Run(Wordlist::Operation::Union, Threads), "a\nb\nc\nd\ne\n");
        EXPECT_EQ(Run(Wordlist::Operation::Difference, Threads), "a\n");
        EXPECT_EQ(Run(Wordlist::Operation::Intersection, Threads), "c\n");
        EXPECT_EQ(Run(Wordlist::Operation::SymmetricDifference, Threads), "a\nc\nd\ne\n");
    }
}

TEST_F(WordlistTest, SingleFileSetOperationsDeduplicate)
{
    Add("b\na\na\n");
    for (const auto Action : {Wordlist::Operation::Union, Wordlist::Operation::Difference,
        Wordlist::Operation::Intersection, Wordlist::Operation::SymmetricDifference})
        EXPECT_EQ(Run(Action), "b\na\n");
}

TEST_F(WordlistTest, ConcurrentInvocationsUseIndependentPools)
{
    Add("CAT'S\nRED-BLUE\n");
    std::vector<std::future<std::string>> Results;
    for (size_t i = 0; i < 8; ++i)
    {
        Results.push_back(std::async(std::launch::async, [&, i] {
            return Run(Wordlist::Operation::Clean, i % 2 == 0 ? 1 : 3);
        }));
    }
    for (auto& Result : Results)
    {
        ASSERT_EQ(Result.wait_for(std::chrono::seconds(10)), std::future_status::ready);
        EXPECT_EQ(Result.get(), "cats\nredblue\nred\nblue\n");
    }
}

TEST_F(WordlistTest, WorksInsideAnotherDispatcherWithTheSameName)
{
    Add("b\na\na\n");
    auto Existing = dispatch::CreateDispatcher("wordlist");
    ASSERT_TRUE(Existing);
    std::promise<std::string> Result;
    auto Done = Result.get_future();
    Existing->PostTask([&] { Result.set_value(Run(Wordlist::Operation::Union, 2)); });
    ASSERT_EQ(Done.wait_for(std::chrono::seconds(10)), std::future_status::ready);
    EXPECT_EQ(Done.get(), "b\na\n");
    EXPECT_EQ(dispatch::GetDispatcher("wordlist"), Existing);
    Existing->Stop();
    EXPECT_TRUE(Existing->Wait());
    dispatch::GlobalDispatcherWait();
}

TEST_F(WordlistTest, RepeatedInputPathsAreSeparateSetOperands)
{
    Add("a\nb\na\n");
    Files.push_back(Files.front());
    EXPECT_EQ(Run(Wordlist::Operation::Union), "a\nb\n");
    EXPECT_EQ(Run(Wordlist::Operation::Difference), "");
    EXPECT_EQ(Run(Wordlist::Operation::Intersection), "a\nb\n");
    EXPECT_EQ(Run(Wordlist::Operation::SymmetricDifference), "");
    Files.push_back(Files.front());
    EXPECT_EQ(Run(Wordlist::Operation::SymmetricDifference), "a\nb\n");
}

TEST_F(WordlistTest, MembershipWorksWithMoreThanSixtyFourInputs)
{
    for (size_t i = 0; i < 70; ++i)
        Add("common\ncommon\n" + std::string(i % 2 == 0 ? "even\neven\n" : "odd\nodd\n"));
    EXPECT_EQ(Run(Wordlist::Operation::Intersection, 16), "common\n");
    EXPECT_EQ(Run(Wordlist::Operation::SymmetricDifference, 16), "even\nodd\n");
    EXPECT_EQ(Run(Wordlist::Operation::Difference, 16), "");
}

TEST_F(WordlistTest, EmptyFileParticipatesInMembership)
{
    Add("a\nb\n");
    Add("");
    EXPECT_EQ(Run(Wordlist::Operation::Intersection), "");
    EXPECT_EQ(Run(Wordlist::Operation::Difference), "a\nb\n");
    EXPECT_EQ(Run(Wordlist::Operation::SymmetricDifference), "a\nb\n");
    Files.erase(Files.begin());
    EXPECT_EQ(Run(Wordlist::Operation::Union), "");
}

TEST_F(WordlistTest, NewlineFormsCommentsAndUnterminatedLastLine)
{
    Add("#skip\r\na\rb\n\r\nc\r#skip-too\r\nfinal");
    EXPECT_EQ(Run(Wordlist::Operation::Union), "a\nb\n\nc\nfinal\n");
    EXPECT_EQ(Run(Wordlist::Operation::Union, 4, true),
        "#skip\na\nb\n\nc\n#skip-too\nfinal\n");
}

TEST_F(WordlistTest, TransformsShareNewlineAndCommentRules)
{
    Add("#skip\r\nZEBRA\rALPHA\n\r\nZEBRA\r#SKIP\r\nFINAL");
    for (const size_t Threads : {size_t{1}, size_t{4}})
    {
        EXPECT_EQ(Run(Wordlist::Operation::Lower, Threads), "zebra\nalpha\n\nfinal\n");
        EXPECT_EQ(Run(Wordlist::Operation::Upper, Threads), "ZEBRA\nALPHA\n\nFINAL\n");
        EXPECT_EQ(Run(Wordlist::Operation::Title, Threads), "Zebra\nAlpha\n\nFinal\n");
        EXPECT_EQ(Run(Wordlist::Operation::Clean, Threads), "zebra\nalpha\nfinal\n");
        EXPECT_EQ(Run(Wordlist::Operation::Lower, Threads, true), "#skip\nzebra\nalpha\n\nfinal\n");
    }
}

TEST_F(WordlistTest, EmptyBaseRemainsEmptyWhenLaterOperandsHaveTasks)
{
    Add("");
    Add("z\na\nz\n");
    Add("");
    for (const size_t Threads : {size_t{1}, size_t{8}})
    {
        EXPECT_EQ(Run(Wordlist::Operation::Difference, Threads), "");
        EXPECT_EQ(Run(Wordlist::Operation::Intersection, Threads), "");
        EXPECT_EQ(Run(Wordlist::Operation::Union, Threads), "z\na\n");
        EXPECT_EQ(Run(Wordlist::Operation::SymmetricDifference, Threads), "z\na\n");
    }
}

TEST_F(WordlistTest, EscapingPreservesSourceOrderAndDoesNotStripHashesOrColons)
{
    Add("z\n$HEX[6100]\na:\n$HEX[ff]\n$HEX[zz]\n$HEX[0]\n$HEX[]\n\n"
        "5f4dcc3b5aa765d61d8327deb882cf99:password\n$HEX[23]\n$HEX[410A42]\n");
    EXPECT_EQ(Run(Wordlist::Operation::Union),
        "z\n$HEX[6100]\n$HEX[613a]\n$HEX[ff]\n$HEX[244845585b7a7a5d]\n"
        "$HEX[244845585b305d]\n$HEX[244845585b5d]\n\n"
        + Util::ForceHexlify("5f4dcc3b5aa765d61d8327deb882cf99:password")
        + "\n#\n$HEX[410a42]\n");
}

TEST_F(WordlistTest, CaseTransformsCombineFilesAndDeduplicateAfterTransform)
{
    Add("HELLO\nhello\n#COMMENT\n");
    Add("WORLD\n$HEX[68656c6c6f]\n");
    EXPECT_EQ(Run(Wordlist::Operation::Lower), "hello\nworld\n");
    EXPECT_EQ(Run(Wordlist::Operation::Upper), "HELLO\nWORLD\n");
    EXPECT_EQ(Run(Wordlist::Operation::Title), "Hello\nWorld\n");
    EXPECT_EQ(Run(Wordlist::Operation::Lower, 4, true), "hello\n#comment\nworld\n");
    EXPECT_EQ(Run(Wordlist::Operation::Upper, 4, true), "HELLO\n#COMMENT\nWORLD\n");
    EXPECT_EQ(Run(Wordlist::Operation::Title, 4, true), "Hello\n#Comment\nWorld\n");
}

TEST_F(WordlistTest, UsesProjectStandardEscapingPolicy)
{
    Add("a \na:\n$HEX[4142]\nAB\n$HEX[zz]\n$HEX[]\n$HEX[7f]\n$HEX[ff]\n");
    EXPECT_EQ(Run(Wordlist::Operation::Union),
        "$HEX[6120]\n$HEX[613a]\nAB\n$HEX[244845585b7a7a5d]\n"
        "$HEX[244845585b5d]\n$HEX[7f]\n$HEX[ff]\n");
}

TEST_F(WordlistTest, TitleUsesAsciiLetterRuns)
{
    Add("hELLO-wORLD\no'NEILL\n123aBC\n");
    EXPECT_EQ(Run(Wordlist::Operation::Title), "Hello-World\nO'Neill\n123Abc\n");
}

TEST_F(WordlistTest, ProjectEscapingAppliesToEveryOperation)
{
    Add("a:b\n$HEX[613a62]\n");
    for (const auto Action : {Wordlist::Operation::Union, Wordlist::Operation::Difference,
        Wordlist::Operation::Intersection, Wordlist::Operation::SymmetricDifference,
        Wordlist::Operation::Lower, Wordlist::Operation::Upper,
        Wordlist::Operation::Title, Wordlist::Operation::Clean})
    {
        const bool Upper = Action == Wordlist::Operation::Upper || Action == Wordlist::Operation::Title;
        EXPECT_EQ(Run(Action), Upper ? "$HEX[413a42]\n" : "$HEX[613a62]\n");
    }
}

TEST_F(WordlistTest, CleanPreservesStageOrderAndSingleCharacterFilter)
{
    Add("CAT'S\nRED-BLUE GREEN\n--\nX\n1\n12\n!\n!!\n\n#COMMENT\n");
    EXPECT_EQ(Run(Wordlist::Operation::Clean),
        "cats\nredbluegreen\nredblue\ngreen\nred\nbluegreen\nblue\nx\n12\n!!\n");
    EXPECT_EQ(Run(Wordlist::Operation::Clean, 4, true),
        "cats\nredbluegreen\nredblue\ngreen\nred\nbluegreen\nblue\nx\n12\n!!\n#comment\n");
}

TEST_F(WordlistTest, NonAsciiBytesArePreservedWithoutTransliteration)
{
    Add("$HEX[c389434f4c45]\n$HEX[ff4142]\n");
    EXPECT_EQ(Run(Wordlist::Operation::Lower), "École\n$HEX[ff6162]\n");
    EXPECT_EQ(Run(Wordlist::Operation::Clean), "École\n$HEX[ff6162]\n");
    EXPECT_EQ(Run(Wordlist::Operation::Upper), "ÉCOLE\n$HEX[ff4142]\n");
}

TEST_F(WordlistTest, CleanDoesNotRepeatPossessiveConversionAfterSplitting)
{
    Add("FOO'S-BAR\nfoo's bar\nfoo bar\nfoo-bar\nfoo's\n");
    EXPECT_EQ(Run(Wordlist::Operation::Clean), "foo'sbar\nfoo's\nbar\nfoobar\nfoo\nfoos\n");
}

TEST_F(WordlistTest, CrLfAtExactChunkBoundariesDoesNotCreateBlankLines)
{
    // With four workers this file uses the minimum 64 KiB chunk size.
    // Exercise boundaries on CR, on LF, and immediately after the CRLF pair.
    for (const size_t Padding : {size_t{65534}, size_t{65535}, size_t{65536}})
    {
        Files.clear();
        std::string Contents(Padding, 'a');
        Contents += "\r\n";
        for (size_t i = 0; i < 40000; ++i) Contents += "b\r\n";
        Contents += "last";
        Add(Contents);
        const auto Expected = std::string(Padding, 'a') + "\nb\nlast\n";
        EXPECT_EQ(Run(Wordlist::Operation::Union, 4), Expected);
        EXPECT_EQ(Run(Wordlist::Operation::Union, 1), Expected);
    }
}

TEST_F(WordlistTest, LargeSingleFileChunksLongLinesAndBatchTransfers)
{
    // A line longer than any chunk is followed by enough records to flush batches.
    std::string Contents(65535, 'a');
    Contents += "\r\n";
    Contents += std::string(4 * 1024 * 1024 + 5, 'z') + "\n";
    for (size_t i = 0; i < 20000; ++i) Contents += "word" + std::to_string(i % 1000) + "\n";
    Contents += "last";
    Add(Contents);
    const auto Reference = Run(Wordlist::Operation::Union, 1);
    EXPECT_EQ(Run(Wordlist::Operation::Union, 8), Reference);
    EXPECT_EQ(Run(Wordlist::Operation::Union, 3), Reference);
    EXPECT_EQ(static_cast<size_t>(std::count(Reference.begin(), Reference.end(), '\n')), 1003u);
    EXPECT_TRUE(Reference.starts_with(std::string(65535, 'a') + "\n"
        + std::string(4 * 1024 * 1024 + 5, 'z') + "\nword0\nword1\n"));
    EXPECT_TRUE(Reference.ends_with("word999\nlast\n"));
}

TEST_F(WordlistTest, MissingFilesDirectoriesAndMissingInputsFailWithoutOutput)
{
    std::ostringstream Output;
    std::string Error;
    EXPECT_FALSE(Wordlist::Process(Files, {}, Output, Error));
    EXPECT_FALSE(Error.empty());
    Files.push_back(Directory / "missing");
    EXPECT_FALSE(Wordlist::Process(Files, {}, Output, Error));
    EXPECT_NE(Error.find("missing"), std::string::npos);
    Files.front() = Directory;
    EXPECT_FALSE(Wordlist::Process(Files, {}, Output, Error));
    EXPECT_TRUE(Output.str().empty());
}

TEST_F(WordlistTest, FailedOutputStreamIsReported)
{
    Add("a\n");
    std::ostringstream Output;
    Output.setstate(std::ios::badbit);
    std::string Error;
    EXPECT_FALSE(Wordlist::Process(Files, {}, Output, Error));
    EXPECT_FALSE(Error.empty());
}

TEST_F(WordlistTest, ProgressRunsOnCallerAndCompletesEveryPhase)
{
    std::string Input;
    for (size_t i = 0; i < 30000; ++i) Input += "word" + std::to_string(i) + "\n";
    Add(Input);
    const std::string Expected = Run(Wordlist::Operation::Union, 1);
    const auto Caller = std::this_thread::get_id();
    std::vector<Wordlist::ProgressInfo> Reports;
    std::mutex ReportMutex;
    const Wordlist::Progress Report = [&](const Wordlist::ProgressInfo& Info)
    {
        EXPECT_EQ(std::this_thread::get_id(), Caller);
        std::lock_guard Lock(ReportMutex);
        Reports.push_back(Info);
    };
    std::ostringstream Output;
    std::string Error;
    ASSERT_TRUE(Wordlist::Process(Files, {Wordlist::Operation::Union, 4, false}, Output, Error, Report)) << Error;
    EXPECT_EQ(Output.str(), Expected);
    ASSERT_FALSE(Reports.empty());
    EXPECT_EQ(Reports.front().Phase, Wordlist::Stage::Mapping);
    EXPECT_EQ(Reports.front().Completed, 0u);
    Wordlist::ProgressInfo Previous = Reports.front();
    size_t Transitions = 0;
    bool IntermediateWriting = false;
    for (const auto& Info : Reports)
    {
        EXPECT_LE(Info.Completed, Info.Total);
        if (Info.Phase == Previous.Phase)
        {
            EXPECT_EQ(Info.Total, Previous.Total);
            EXPECT_GE(Info.Completed, Previous.Completed);
        }
        else
        {
            EXPECT_EQ(Previous.Completed, Previous.Total);
            EXPECT_EQ(static_cast<int>(Info.Phase), static_cast<int>(Previous.Phase) + 1);
            EXPECT_EQ(Info.Completed, 0u);
            ++Transitions;
        }
        if (Info.Phase == Wordlist::Stage::Writing && Info.Completed > 0 && Info.Completed < Info.Total)
            IntermediateWriting = true;
        Previous = Info;
    }
    EXPECT_EQ(Transitions, 3u);
    EXPECT_TRUE(IntermediateWriting);
    EXPECT_EQ(Reports.back().Phase, Wordlist::Stage::Writing);
    EXPECT_EQ(Reports.back().Completed, 30000u);
    EXPECT_EQ(Reports.back().Total, 30000u);
}

TEST_F(WordlistTest, EmptyInputReportsZeroWritingAndErrorsDoNotReportSuccess)
{
    Add("");
    std::vector<Wordlist::ProgressInfo> Reports;
    const Wordlist::Progress Report = [&](const auto& Info) { Reports.push_back(Info); };
    std::ostringstream Output;
    std::string Error;
    ASSERT_TRUE(Wordlist::Process(Files, {}, Output, Error, Report));
    ASSERT_FALSE(Reports.empty());
    EXPECT_EQ(Reports.back().Phase, Wordlist::Stage::Writing);
    EXPECT_EQ(Reports.back().Completed, 0u);
    EXPECT_EQ(Reports.back().Total, 0u);
    Reports.clear();
    Files.clear();
    Add("a\n");
    Output.setstate(std::ios::badbit);
    EXPECT_FALSE(Wordlist::Process(Files, {}, Output, Error, Report));
    ASSERT_FALSE(Reports.empty());
    EXPECT_EQ(Reports.back().Phase, Wordlist::Stage::Writing);
    EXPECT_EQ(Reports.back().Completed, 0u);
    EXPECT_EQ(Reports.back().Total, 1u);
}

TEST_F(WordlistTest, NamedPipesAreRejectedWithoutWaitingForAWriter)
{
    const auto Path = Directory / "pipe";
    ASSERT_EQ(mkfifo(Path.c_str(), 0600), 0);
    Files.push_back(Path);
    std::ostringstream Output;
    std::string Error;
    EXPECT_FALSE(Wordlist::Process(Files, {}, Output, Error));
    EXPECT_FALSE(Error.empty());
    EXPECT_TRUE(Output.str().empty());
}

TEST(Wordlist, ParsesAllOperations)
{
    for (const std::string_view Name : {"union", "difference", "intersection", "symmetric-difference",
        "lower", "upper", "title", "clean"}) EXPECT_TRUE(Wordlist::ParseOperation(Name));
    EXPECT_FALSE(Wordlist::ParseOperation("unknown"));
}

namespace
{
// Inputs here are already logical words: do not recursively decode nested wrappers.
std::string ExpectedMappedOutput(const std::vector<std::string>& LogicalWords)
{
    std::vector<std::string> Escaped;
    for (const auto& Word : LogicalWords) Escaped.push_back(Util::Hexlify(Word));
    std::sort(Escaped.begin(), Escaped.end());
    Escaped.erase(std::unique(Escaped.begin(), Escaped.end()), Escaped.end());
    std::string Output;
    for (const auto& Word : Escaped) Output += Word + "\n";
    return Output;
}

std::string ExpectedOrderedOutput(const std::vector<std::string>& LogicalWords)
{
    std::set<std::string> Seen;
    std::string Output;
    for (const auto& Word : LogicalWords)
        if (Seen.insert(Word).second) Output += Util::Hexlify(Word) + "\n";
    return Output;
}
}

TEST_F(WordlistTest, EveryModeUsesBoundedWritesForLongAndEscapedWords)
{
    const std::vector<std::string> Words = {std::string(65535, 'Z'), std::string(70007, 'H'),
        std::string(40001, '\0'), "$HEX[41]", "TAIL"};
    std::string Input;
    for (const auto& Word : Words) Input += Util::ForceHexlify(Word) + "\r\n";
    Input += Util::ForceHexlify(Words.front()) + "\n";
    Add(Input);
    for (const auto Action : {Wordlist::Operation::Union, Wordlist::Operation::Difference,
        Wordlist::Operation::Intersection, Wordlist::Operation::SymmetricDifference,
        Wordlist::Operation::Lower, Wordlist::Operation::Upper,
        Wordlist::Operation::Title, Wordlist::Operation::Clean})
    {
        auto Logical = Words;
        for (auto& Word : Logical)
        {
            if (Action == Wordlist::Operation::Lower || Action == Wordlist::Operation::Clean)
                Word = Util::ToLower(Word);
            else if (Action == Wordlist::Operation::Upper) Word = Util::ToUpper(Word);
            else if (Action == Wordlist::Operation::Title) Word = Util::ToTitle(Word);
        }
        RecordingOutputBuffer Buffer;
        std::ostream Output(&Buffer);
        std::string Error;
        std::vector<Wordlist::ProgressInfo> Reports;
        const auto Caller = std::this_thread::get_id();
        const Wordlist::Progress Report = [&](const auto& Info)
        {
            EXPECT_EQ(std::this_thread::get_id(), Caller);
            Reports.push_back(Info);
        };
        ASSERT_TRUE(Wordlist::Process(Files, {Action, 3, false}, Output, Error, Report)) << Error;
        EXPECT_TRUE(Error.empty());
        EXPECT_EQ(Buffer.Contents, ExpectedOrderedOutput(Logical));
        ASSERT_FALSE(Buffer.WriteSizes.empty());
        for (const size_t Size : Buffer.WriteSizes) EXPECT_LE(Size, 65536u);
        ASSERT_FALSE(Reports.empty());
        EXPECT_EQ(Reports.back().Phase, Wordlist::Stage::Writing);
        EXPECT_EQ(Reports.back().Completed, Words.size());
        EXPECT_EQ(Reports.back().Total, Words.size());
    }
}

TEST_F(WordlistTest, BothWritersReportBulkWriteAndFinalFlushFailures)
{
    Add(std::string(70000, 'A') + "\n");
    for (const auto Action : {Wordlist::Operation::Union, Wordlist::Operation::Lower})
        for (const bool FailWrite : {true, false})
        {
            RecordingOutputBuffer Buffer;
            Buffer.FailWrite = FailWrite;
            Buffer.FailFlush = !FailWrite;
            std::ostream Output(&Buffer);
            std::string Error;
            std::vector<Wordlist::ProgressInfo> Reports;
            const Wordlist::Progress Report = [&](const auto& Info) { Reports.push_back(Info); };
            EXPECT_FALSE(Wordlist::Process(Files, {Action, 3, false}, Output, Error, Report));
            EXPECT_EQ(Error, FailWrite ? "Unable to write wordlist output." : "Unable to flush wordlist output.");
            ASSERT_FALSE(Reports.empty());
            EXPECT_EQ(Reports.back().Phase, Wordlist::Stage::Writing);
            EXPECT_EQ(Reports.back().Completed, 0u);
            EXPECT_EQ(Reports.back().Total, 1u);
        }
}

TEST_F(WordlistTest, MappedSetOperandsCanonicalizePlainAndMixedCaseHexAcrossFiles)
{
    Add("A\n$HEX[41]\nJ\n$HEX[4a]\né\nleft\n");
    Add("$HEX[41]\n$HEX[4A]\n$HEX[c3A9]\npair\nright\n");
    Add("A\nJ\n$HEX[C3a9]\npair\nthird\n");
    for (const size_t Threads : {size_t{1}, size_t{8}})
    {
        EXPECT_EQ(Run(Wordlist::Operation::Union, Threads),
            ExpectedOrderedOutput({"A", "J", "é", "left", "pair", "right", "third"}));
        EXPECT_EQ(Run(Wordlist::Operation::Difference, Threads), "left\n");
        EXPECT_EQ(Run(Wordlist::Operation::Intersection, Threads),
            ExpectedOrderedOutput({"A", "J", "é"}));
        EXPECT_EQ(Run(Wordlist::Operation::SymmetricDifference, Threads),
            ExpectedOrderedOutput({"A", "J", "é", "left", "right", "third"}));
    }
}

TEST_F(WordlistTest, AllSetModesKeepUnsortedFirstOccurrencesAcrossFileOperands)
{
    Add("z\nb\ny\na\nb\n$HEX[7A]\n");
    Add("y\nc\n$HEX[62]\nc\n");
    Add("$HEX[79]\nd\nc\nd\n");
    for (const size_t Threads : {size_t{1}, size_t{3}, size_t{8}, size_t{0}})
    {
        EXPECT_EQ(Run(Wordlist::Operation::Union, Threads), "z\nb\ny\na\nc\nd\n");
        EXPECT_EQ(Run(Wordlist::Operation::Intersection, Threads), "y\n");
        EXPECT_EQ(Run(Wordlist::Operation::Difference, Threads), "z\na\n");
        EXPECT_EQ(Run(Wordlist::Operation::SymmetricDifference, Threads), "z\ny\na\nd\n");
    }
    std::reverse(Files.begin(), Files.end());
    EXPECT_EQ(Run(Wordlist::Operation::Union), "y\nd\nc\nb\nz\na\n");
    EXPECT_EQ(Run(Wordlist::Operation::Difference), "d\n");
    EXPECT_EQ(Run(Wordlist::Operation::SymmetricDifference), "y\nd\nz\na\n");
}

TEST_F(WordlistTest, CaseModesKeepFirstTransformedOccurrenceAcrossUnsortedFiles)
{
    Add("ZEBRA\nalpha\n$HEX[7a65627261]\n#SKIP\n");
    Add("YAK\nzebra\nBeta\n$HEX[616c706861]\n");
    Add("alpha\nOMEGA\nbeta\n");
    for (const size_t Threads : {size_t{1}, size_t{3}, size_t{8}, size_t{0}})
    {
        EXPECT_EQ(Run(Wordlist::Operation::Lower, Threads), "zebra\nalpha\nyak\nbeta\nomega\n");
        EXPECT_EQ(Run(Wordlist::Operation::Upper, Threads), "ZEBRA\nALPHA\nYAK\nBETA\nOMEGA\n");
        EXPECT_EQ(Run(Wordlist::Operation::Title, Threads), "Zebra\nAlpha\nYak\nBeta\nOmega\n");
    }
}

TEST_F(WordlistTest, CleanKeepsJoinedBeforePartsAndGlobalFirstCandidateAcrossFiles)
{
    Add("CAT'S\nRED-BLUE GREEN\nred-blue\n$HEX[4341542753]\nX\n1\n--\n");
    Add("BLUE-GREEN\nZED'S-BLUE'S\nred\ncat's\n!!\n");
    const std::string Expected = "cats\nredbluegreen\nredblue\ngreen\nred\nbluegreen\nblue\nx\n"
        "zed'sblues\nzed's\nblues\n!!\n";
    for (const size_t Threads : {size_t{1}, size_t{3}, size_t{8}, size_t{0}})
        EXPECT_EQ(Run(Wordlist::Operation::Clean, Threads), Expected);
}

TEST_F(WordlistTest, EveryModeIsDeterministicAcrossDescendingChunksAndDistantAliases)
{
    std::string Source;
    std::string Second;
    std::string Third;
    std::vector<std::string> All, Common, Kept, Odd, Lower, Upper;
    // Descending fixed-width suffixes deliberately oppose lexical sorting.
    // Duplicated raw/hex lines cross the minimum 64 KiB chunks and batch flushes.
    for (size_t i = 10000; i != 0; --i)
    {
        const auto Word = "Zword" + std::to_string(100000 + i);
        Source += Word + "\r\n" + Util::ForceHexlify(Word) + "\n";
        All.push_back(Word);
        Lower.push_back(Util::ToLower(Word));
        Upper.push_back(Util::ToUpper(Word));
        if (i % 2 == 0) Second += Util::ForceHexlify(Word) + "\n" + Word + "\n";
        if (i % 3 == 0) Third += Word + "\r";
        if (i % 6 == 0) Common.push_back(Word);
        if (i % 2 != 0 && i % 3 != 0) Kept.push_back(Word);
        if ((i % 2 == 0) == (i % 3 == 0)) Odd.push_back(Word);
    }
    Source += "Zword110000\n$HEX[5a776f7264313030303031]\n";
    Second += "Ylater\nAlater\nYlater\n";
    Third += "$HEX[596c61746572]\nXlast";
    Add(Source);
    Add(Second);
    Add(Third);
    All.insert(All.end(), {"Ylater", "Alater", "Xlast"});
    Odd.insert(Odd.end(), {"Alater", "Xlast"});
    Lower.insert(Lower.end(), {"ylater", "alater", "xlast"});
    Upper.insert(Upper.end(), {"YLATER", "ALATER", "XLAST"});
    const auto UnionOutput = ExpectedOrderedOutput(All);
    const auto IntersectionOutput = ExpectedOrderedOutput(Common);
    const auto DifferenceOutput = ExpectedOrderedOutput(Kept);
    const auto ParityOutput = ExpectedOrderedOutput(Odd);
    const auto LowerOutput = ExpectedOrderedOutput(Lower);
    const auto UpperOutput = ExpectedOrderedOutput(Upper);
    for (const size_t Threads : {size_t{1}, size_t{3}, size_t{8}})
        for (size_t Repeat = 0; Repeat < 2; ++Repeat)
        {
            EXPECT_EQ(Run(Wordlist::Operation::Union, Threads), UnionOutput);
            EXPECT_EQ(Run(Wordlist::Operation::Intersection, Threads), IntersectionOutput);
            EXPECT_EQ(Run(Wordlist::Operation::Difference, Threads), DifferenceOutput);
            EXPECT_EQ(Run(Wordlist::Operation::SymmetricDifference, Threads), ParityOutput);
            EXPECT_EQ(Run(Wordlist::Operation::Lower, Threads), LowerOutput);
            EXPECT_EQ(Run(Wordlist::Operation::Upper, Threads), UpperOutput);
            EXPECT_EQ(Run(Wordlist::Operation::Title, Threads), UnionOutput);
            EXPECT_EQ(Run(Wordlist::Operation::Clean, Threads), LowerOutput);
        }
}

TEST_F(WordlistTest, CleanCandidateOrdinalsStayOrderedAcrossChunksAndFiles)
{
    std::string Input;
    std::vector<std::string> Candidates;
    for (size_t i = 6000; i != 0; --i)
    {
        const auto Prefix = "ZED" + std::to_string(100000 + i);
        const auto Word = Prefix + "-BLUE GREEN";
        Input += Word + "\n" + Util::ForceHexlify(Word) + "\r\n";
        const auto Lower = Util::ToLower(Prefix);
        Candidates.insert(Candidates.end(), {Lower + "bluegreen", Lower + "blue",
            "green", Lower, "bluegreen", "blue"});
    }
    Add(Input);
    Add("BLUE-GREEN\nZED106000-BLUE GREEN\nOMEGA-ALPHA\n$HEX[4f4d4547412d414c504841]\n");
    Candidates.insert(Candidates.end(), {"omegaalpha", "omega", "alpha"});
    const auto Expected = ExpectedOrderedOutput(Candidates);
    for (const size_t Threads : {size_t{1}, size_t{3}, size_t{8}})
        for (size_t Repeat = 0; Repeat < 2; ++Repeat)
            EXPECT_EQ(Run(Wordlist::Operation::Clean, Threads), Expected);
}

TEST_F(WordlistTest, MappedBinarySetOperandsAcceptRawNulAndDecodeHexOnlyOnce)
{
    const std::string Binary = std::string("A\0", 2) + static_cast<char>(0xff);
    const std::string Nul(1, '\0');
    Add(Binary + "\n" + Nul + "\n$HEX[4100Ff]\n$HEX[00]\n"
        "$HEX[244845585b34315d]\n$HEX[zz]\n$HEX[]\nleft\n");
    Add("$HEX[4100ff]\n" + Nul + "\n$HEX[244845585b34315d]\n"
        "$HEX[244845585b7a7a5d]\n$HEX[244845585b5d]\nright\n");
    const std::vector<std::string> Common = {Binary, Nul, "$HEX[41]", "$HEX[zz]", "$HEX[]"};
    auto Union = Common;
    Union.insert(Union.end(), {"left", "right"});
    for (const size_t Threads : {size_t{1}, size_t{6}})
    {
        EXPECT_EQ(Run(Wordlist::Operation::Union, Threads), ExpectedOrderedOutput(Union));
        EXPECT_EQ(Run(Wordlist::Operation::Intersection, Threads), ExpectedOrderedOutput(Common));
        EXPECT_EQ(Run(Wordlist::Operation::Difference, Threads), "left\n");
        EXPECT_EQ(Run(Wordlist::Operation::SymmetricDifference, Threads), "left\nright\n");
    }
}

TEST_F(WordlistTest, DifferenceDistinguishesNestedLiteralWrapperFromDecodedA)
{
    Add("A\n$HEX[41]\n$HEX[244845585b34315d]\n$HEX[zz]\n$HEX[]\n");
    Add("$HEX[41]\n$HEX[244845585b7a7a5d]\n");
    EXPECT_EQ(Run(Wordlist::Operation::Difference, 8),
        ExpectedOrderedOutput({"$HEX[41]", "$HEX[]"}));
    Add("$HEX[244845585b34315d]\n$HEX[244845585b5d]\n");
    EXPECT_EQ(Run(Wordlist::Operation::Difference, 8), "");
}

TEST_F(WordlistTest, MappedSetOutputsPreserveSourceOrderIncludingEscapedPrefixes)
{
    const std::vector<std::string> Logical = {std::string(1, '\0'), std::string(2, '\0'),
        "$HEX[]", "$HEX[zz]", "$HEX[41]", "a:", "a ", "a\t", "é",
        "\xef\xb7\x90", "\xef\xbf\xbe", "\xee\x80\x80", "\xed\xa0\x80",
        "\xc2\x85", "\xf0\x9f\x98\x80", "z"};
    std::string Input;
    for (const auto& Word : Logical)
    {
        Input += Util::ForceHexlify(Word) + "\n";
        Input += Util::ForceHexlify(Word) + "\n";
    }
    Add(Input);
    const auto Expected = ExpectedOrderedOutput(Logical);
    ASSERT_LT(Expected.find("$HEX[00]\n"), Expected.find("$HEX[0000]\n"));
    // The virtual escaped-sort oracle remains distinct from ordered file output.
    const auto Sorted = ExpectedMappedOutput(Logical);
    EXPECT_LT(Sorted.find("$HEX[0000]\n"), Sorted.find("$HEX[00]\n"));
    EXPECT_NE(Expected, Sorted);
    // Empty additional operands retain the corpus for difference and parity.
    Add("");
    for (const size_t Threads : {size_t{1}, size_t{8}})
    {
        EXPECT_EQ(Run(Wordlist::Operation::Union, Threads), Expected);
        EXPECT_EQ(Run(Wordlist::Operation::Difference, Threads), ExpectedOrderedOutput(Logical));
        EXPECT_EQ(Run(Wordlist::Operation::SymmetricDifference, Threads), Expected);
    }
    Files.pop_back();
    Add(Input);
    EXPECT_EQ(Run(Wordlist::Operation::Intersection, 8), Expected);
}

TEST_F(WordlistTest, MappedSourceAndLaterOperandViewsSurviveThroughStreamingOutput)
{
    // Exceed the 64 KiB writer buffer with both borrowed raw and decoded output.
    const std::string Plain(70003, 'p');
    const std::string Printable(70007, 'h');
    const std::string Binary(40001, '\0');
    const std::vector<std::string> Logical = {Plain, Binary, Printable, "tail"};
    Add(Plain + "\n" + Util::ForceHexlify(Binary) + "\n");
    Add(Util::ForceHexlify(Printable) + "\ntail");
    const auto Expected = ExpectedOrderedOutput(Logical);
    EXPECT_EQ(Run(Wordlist::Operation::Union, 8), Expected);
    EXPECT_EQ(Run(Wordlist::Operation::SymmetricDifference, 8), Expected);
    EXPECT_EQ(Run(Wordlist::Operation::Difference, 8), ExpectedOrderedOutput({Plain, Binary}));
    Add(Util::ForceHexlify(Plain) + "\n" + Util::ForceHexlify(Printable) + "\n"
        + Util::ForceHexlify(Binary) + "\ntail\n");
    EXPECT_EQ(Run(Wordlist::Operation::Union, 8), Expected);
    EXPECT_EQ(Run(Wordlist::Operation::Intersection, 8), "");
    // Two full operands also exercise intersection output borrowed from mappings.
    Files.erase(Files.begin(), Files.begin() + 2);
    Files.push_back(Files.front());
    EXPECT_EQ(Run(Wordlist::Operation::Intersection, 8),
        ExpectedOrderedOutput({Plain, Printable, Binary, "tail"}));
}

TEST_F(WordlistTest, DifferenceRepeatedMappedPathRemovesEveryCanonicalSourceWord)
{
    Add("A\n$HEX[41]\n$HEX[00]\n" + std::string(1, '\0')
        + "\n$HEX[244845585b34315d]\n$HEX[]\nlast");
    const auto Source = Files.front();
    Files.push_back(Source);
    Files.push_back(Source);
    for (const size_t Threads : {size_t{1}, size_t{8}})
        EXPECT_EQ(Run(Wordlist::Operation::Difference, Threads), "");
}

TEST_F(WordlistTest, DifferenceTinyBaseAndTwoHundredThousandSubtractionRecords)
{
    Add("remove\nkeep\n$HEX[72656d6f7665]\nkeep\n");
    const std::string Unrelated = std::string(192, 'x') + "-unrelated\n";
    std::string Subtraction;
    Subtraction.reserve(200000 * Unrelated.size());
    for (size_t i = 0; i < 200000; ++i)
        Subtraction += i % 997 == 0 ? "$HEX[72656D6F7665]\n" : Unrelated;
    Add(Subtraction);
    for (const size_t Threads : {size_t{1}, size_t{8}})
        EXPECT_EQ(Run(Wordlist::Operation::Difference, Threads), "keep\n");
    // This is a result/stress test, not proof of a subtraction allocation bound.
}

TEST_F(WordlistTest, DifferenceParallelCountingAndRepeatedAtomicBitmapRemoval)
{
    std::string Source;
    std::string Subtraction;
    std::vector<std::string> Kept;
    for (size_t i = 0; i < 12000; ++i)
    {
        const auto Word = "key-" + std::to_string(i);
        Source += Word + "\n" + Util::ForceHexlify(Word) + "\n" + Word + "\n";
        if (i % 3 == 0) Kept.push_back(Word);
        else
            for (size_t Repeat = 0; Repeat < 4; ++Repeat)
                Subtraction += Word + "\n" + Util::ForceHexlify(Word) + "\n";
    }
    Add(Source);
    Add(Subtraction);
    Add(Subtraction);
    Files.push_back(Files[1]);
    const auto Expected = ExpectedOrderedOutput(Kept);
    for (const size_t Threads : {size_t{1}, size_t{4}, size_t{8}})
        for (size_t Repeat = 0; Repeat < 2; ++Repeat)
            EXPECT_EQ(Run(Wordlist::Operation::Difference, Threads), Expected);
}

TEST_F(WordlistTest, DifferenceProgressExplicitlyOrdersIndexingAndSubtracting)
{
    // The original public ordinal values remain unchanged, despite the new order.
    static_assert(static_cast<int>(Wordlist::Stage::Mapping) == 0);
    static_assert(static_cast<int>(Wordlist::Stage::Reading) == 1);
    static_assert(static_cast<int>(Wordlist::Stage::Reducing) == 2);
    static_assert(static_cast<int>(Wordlist::Stage::Writing) == 3);
    Add("keep\nremove\n$HEX[72656d6f7665]\n");
    Add("remove\nremove\n");
    const std::vector<Wordlist::Stage> Expected = {Wordlist::Stage::Mapping,
        Wordlist::Stage::Reading, Wordlist::Stage::Indexing, Wordlist::Stage::Subtracting,
        Wordlist::Stage::Reducing, Wordlist::Stage::Writing};
    for (const size_t Threads : {size_t{1}, size_t{8}})
    {
        const auto Caller = std::this_thread::get_id();
        std::vector<Wordlist::ProgressInfo> Reports;
        std::ostringstream Output;
        std::string Error;
        const Wordlist::Progress Report = [&](const auto& Info) {
            EXPECT_EQ(std::this_thread::get_id(), Caller);
            Reports.push_back(Info);
        };
        ASSERT_TRUE(Wordlist::Process(Files, {Wordlist::Operation::Difference, Threads, false},
            Output, Error, Report)) << Error;
        EXPECT_TRUE(Error.empty());
        EXPECT_EQ(Output.str(), "keep\n");
        ASSERT_FALSE(Reports.empty());
        std::vector<Wordlist::Stage> Actual;
        auto Previous = Reports.front();
        EXPECT_EQ(Previous.Completed, 0u);
        for (const auto& Info : Reports)
        {
            EXPECT_LE(Info.Completed, Info.Total);
            if (Actual.empty() || Actual.back() != Info.Phase)
            {
                if (!Actual.empty()) EXPECT_EQ(Previous.Completed, Previous.Total);
                EXPECT_EQ(Info.Completed, 0u);
                Actual.push_back(Info.Phase);
            }
            else
            {
                EXPECT_EQ(Info.Total, Previous.Total);
                EXPECT_GE(Info.Completed, Previous.Completed);
            }
            Previous = Info;
        }
        EXPECT_EQ(Actual, Expected);
        EXPECT_EQ(Reports.back().Completed, 1u);
        EXPECT_EQ(Reports.back().Total, 1u);
    }
}

TEST_F(WordlistTest, DifferencePreservesSourceOrderRatherThanEscapedSortOrder)
{
    Add("z\nb\n$HEX[6100]\na:\na\nb\n$HEX[7a]\n");
    Add("b\n");
    for (const size_t Threads : {size_t{1}, size_t{4}, size_t{8}})
        EXPECT_EQ(Run(Wordlist::Operation::Difference, Threads), "z\n$HEX[6100]\n$HEX[613a]\na\n");
    Files.pop_back();
    EXPECT_EQ(Run(Wordlist::Operation::Difference, 4), "z\nb\n$HEX[6100]\n$HEX[613a]\na\n");
}

TEST_F(WordlistTest, DifferenceSourceOrderHandlesCommentsEmptyWordsAndNewlineForms)
{
    Add("z\r\n#skip\r$HEX[23666f6f]\n\nb\r\n$HEX[00]\rz\n");
    Add("b\n");
    EXPECT_EQ(Run(Wordlist::Operation::Difference, 4), "z\n#foo\n\n$HEX[00]\n");
    EXPECT_EQ(Run(Wordlist::Operation::Difference, 4, true), "z\n#skip\n#foo\n\n$HEX[00]\n");
}

TEST_F(WordlistTest, DifferenceOrderAndDeduplicationAreStableAcrossChunks)
{
    std::string Source;
    std::string Removed;
    std::vector<std::string> Kept;
    for (size_t i = 20000; i != 0; --i)
    {
        const auto Word = "descending-word-" + std::to_string(i);
        Source += Util::ForceHexlify(Word) + "\n" + Word + "\n";
        if (i % 3 == 0) Removed += Word + "\n";
        else Kept.push_back(Word);
    }
    // Repeat across distant chunks: only the earliest surviving spelling emits.
    Source += "descending-word-20000\n$HEX[64657363656e64696e672d776f72642d32]\n";
    Add(Source);
    Add(Removed);
    const auto Expected = ExpectedOrderedOutput(Kept);
    for (const size_t Threads : {size_t{1}, size_t{4}, size_t{8}})
        EXPECT_EQ(Run(Wordlist::Operation::Difference, Threads), Expected);
}