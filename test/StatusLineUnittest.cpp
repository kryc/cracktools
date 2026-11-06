#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <sstream>
#include <streambuf>
#include <string>
#include <string_view>
#include <utility>

#include "../src/StatusLine.hpp"

namespace
{
using cracktools::StatusLine;
using namespace std::chrono_literals;

class StatusLineTest : public ::testing::Test
{
protected:
    StatusLine::Clock::time_point Time{};
    std::ostringstream Output;
    StatusLine Line{Output, true, StatusLine::Labels::Compact,
        StatusLine::Mode::Updating, 200ms, [this] { return Time; }};
};

class RejectingBuffer : public std::streambuf
{
protected:
    int_type overflow(int_type) override { return traits_type::eof(); }
    std::streamsize xsputn(const char*, std::streamsize) override { return 0; }
    int sync() override { return -1; }
};
}

TEST_F(StatusLineTest, RendersInRegistrationOrderInsteadOfAlphabeticalKeyOrder)
{
    const auto Zebra = Line.Register("zebra", "Zebra", "z");
    const auto Alpha = Line.Register("alpha", "Alpha", "a");
    const auto Middle = Line.Register("middle", "Middle", "m");
    ASSERT_TRUE(Line.Set(Zebra, 3));
    ASSERT_TRUE(Line.Set(Alpha, 1));
    ASSERT_TRUE(Line.Set(Middle, 2));
    EXPECT_EQ(Line.Render(), "z: 3 a: 1 m: 2");
    Line.SetLabels(StatusLine::Labels::Full);
    EXPECT_EQ(Line.Render(), "Zebra: 3 Alpha: 1 Middle: 2");
}

TEST_F(StatusLineTest, EmptyAbbreviationFallsBackToFullNameAndEmptyFullNameToKey)
{
    ASSERT_TRUE(Line.Set(Line.Register("full", "Full name", ""), 1));
    ASSERT_TRUE(Line.Set(Line.Register("fallback", "", ""), 2));
    ASSERT_TRUE(Line.Set(Line.Register("key", "", "k"), 3));
    EXPECT_EQ(Line.Render(), "Full name: 1 fallback: 2 k: 3");
    Line.SetLabels(StatusLine::Labels::Full);
    EXPECT_EQ(Line.Render(), "Full name: 1 fallback: 2 key: 3");
}

TEST_F(StatusLineTest, HandlesRemainStableAcrossManyRegistrations)
{
    const auto First = Line.Register("original", "Original", "o");
    ASSERT_EQ(First, 0u);
    ASSERT_TRUE(Line.Set(First, 7));
    for (size_t Index = 0; Index < 2048; ++Index)
    {
        const std::string Key = "field-" + std::to_string(Index);
        const auto Id = Line.Register(Key, Key, "");
        ASSERT_EQ(Id, Index + 1);
        EXPECT_EQ(Line.Find(Key), Id);
    }
    EXPECT_EQ(Line.Find("original"), First);
    ASSERT_TRUE(Line.Set(First, 9));
    const auto Last = Line.Find("field-2047");
    ASSERT_TRUE(Line.Set(Last, 11));
    EXPECT_EQ(Line.Render(), "o: 9 field-2047: 11");
    ASSERT_TRUE(Line.Clear(First));
    EXPECT_EQ(Line.Render(), "field-2047: 11");
}

TEST_F(StatusLineTest, DuplicateAndEmptyKeysAreRejectedWithoutChangingRegistry)
{
    const auto Original = Line.Register("key", "Original", "o");
    ASSERT_TRUE(Line.Set(Original, 42));
    EXPECT_EQ(Line.Register("key", "Replacement", "r", StatusLine::Format::Bytes),
        StatusLine::InvalidField);
    EXPECT_EQ(Line.Register("", "Empty", "e"), StatusLine::InvalidField);
    EXPECT_EQ(Line.Find("key"), Original);
    EXPECT_EQ(Line.Find(""), StatusLine::InvalidField);
    EXPECT_EQ(Line.Render(), "o: 42");
    EXPECT_EQ(Line.Register("next", "Next", "n"), Original + 1);
}

TEST_F(StatusLineTest, TypedNumbersPreserveExactUnsignedMaximumSignedNegativeAndDouble)
{
    const auto Unsigned = Line.Register("unsigned", "Unsigned", "u");
    const auto Signed = Line.Register("signed", "Signed", "s", StatusLine::Format::Integer);
    const auto Floating = Line.Register("double", "Double", "d",
        StatusLine::Format::Number, "", 2);
    ASSERT_TRUE(Line.Set(Unsigned, std::numeric_limits<uint64_t>::max()));
    ASSERT_TRUE(Line.Set(Signed, int64_t{-123456789}));
    ASSERT_TRUE(Line.Set(Floating, 12.25));
    EXPECT_EQ(Line.Render(), "u: 18446744073709551615 s: -123456789 d: 12.25");
    ASSERT_TRUE(Line.Set(Signed, std::numeric_limits<int64_t>::min()));
    EXPECT_EQ(Line.Render(), "u: 18446744073709551615 s: -9223372036854775808 d: 12.25");
}

TEST_F(StatusLineTest, TextValuesOwnCopiesOfMutableMovedTemporaryAndStringViewInput)
{
    const auto MutableId = Line.Register("mutable", "Mutable", "m", StatusLine::Format::Text);
    const auto MovedId = Line.Register("moved", "Moved", "mv");
    const auto TemporaryId = Line.Register("temporary", "Temporary", "t");
    const auto ViewId = Line.Register("view", "View", "v");
    {
        std::string Mutable = "mutable";
        std::string Moved = "moved";
        std::string Backing = "prefix-view-suffix";
        ASSERT_TRUE(Line.Set(MutableId, Mutable));
        ASSERT_TRUE(Line.Set(MovedId, std::move(Moved)));
        ASSERT_TRUE(Line.Set(TemporaryId, std::string("temporary")));
        ASSERT_TRUE(Line.Set(ViewId, std::string_view(Backing).substr(7, 4)));
        Mutable.assign("changed");
        Moved.assign("changed");
        Backing.assign("changed");
    }
    EXPECT_EQ(Line.Render(), "m: mutable mv: moved t: temporary v: view");
}

TEST_F(StatusLineTest, RegistrationPrefixAndUnitOwnTheirText)
{
    StatusLine::FieldId Id = StatusLine::InvalidField;
    {
        std::string Key = "key", Full = "Full", Short = "f", Unit = "items", Prefix = "phase";
        Id = Line.Register(Key, Full, Short, StatusLine::Format::Integer, Unit);
        Line.SetPrefix(Prefix);
        Key.clear();
        Full.clear();
        Short.clear();
        Unit.clear();
        Prefix.clear();
    }
    ASSERT_TRUE(Line.Set(Id, 2));
    EXPECT_EQ(Line.Find("key"), Id);
    EXPECT_EQ(Line.Render(), "phase f: 2 items");
    {
        std::string Unit = "words";
        ASSERT_TRUE(Line.SetUnit(Id, Unit));
        Unit.clear();
    }
    Line.SetLabels(StatusLine::Labels::Full);
    EXPECT_EQ(Line.Render(), "phase Full: 2 words");
}

TEST_F(StatusLineTest, SetByKeyAndFindHandleMissingKeysAndInvalidHandles)
{
    const auto Id = Line.Register("value", "Value", "v");
    EXPECT_EQ(Line.Find("value"), Id);
    EXPECT_EQ(Line.Find("missing"), StatusLine::InvalidField);
    ASSERT_TRUE(Line.Set("value", uint64_t{10}));
    EXPECT_EQ(Line.Render(), "v: 10");
    ASSERT_TRUE(Line.Set("value", -3));
    EXPECT_EQ(Line.Render(), "v: -3");
    ASSERT_TRUE(Line.Set("value", 1.5));
    EXPECT_EQ(Line.Render(), "v: 1.5");
    ASSERT_TRUE(Line.Set("value", std::string_view("text")));
    EXPECT_EQ(Line.Render(), "v: text");
    EXPECT_FALSE(Line.Set("missing", 1));
    EXPECT_FALSE(Line.Set("missing", 1.5));
    EXPECT_FALSE(Line.Set("missing", std::string_view("text")));
    for (const auto Invalid : {Id + 1, StatusLine::InvalidField})
    {
        EXPECT_FALSE(Line.Set(Invalid, 1));
        EXPECT_FALSE(Line.Set(Invalid, 1.5));
        EXPECT_FALSE(Line.Set(Invalid, std::string_view("text")));
        EXPECT_FALSE(Line.SetVisible(Invalid, false));
        EXPECT_FALSE(Line.SetUnit(Invalid, "words"));
        EXPECT_FALSE(Line.Clear(Invalid));
    }
    EXPECT_EQ(Line.Render(), "v: text");
}

TEST_F(StatusLineTest, UnsetHiddenAndClearedValuesAreOmittedDuringStageChanges)
{
    const auto Count = Line.Register("count", "Count", "c");
    const auto Optional = Line.Register("optional", "Optional", "o");
    EXPECT_TRUE(Line.Render().empty());
    EXPECT_FALSE(Line.Update());
    EXPECT_TRUE(Output.str().empty());
    Line.SetPrefix("scan");
    ASSERT_TRUE(Line.Set(Count, 0));
    EXPECT_EQ(Line.Render(), "scan c: 0");
    ASSERT_TRUE(Line.Set(Optional, std::string_view("")));
    EXPECT_EQ(Line.Render(), "scan c: 0 o: ");
    ASSERT_TRUE(Line.SetVisible(Count, false));
    EXPECT_EQ(Line.Render(), "scan o: ");
    ASSERT_TRUE(Line.Set(Count, 5));
    ASSERT_TRUE(Line.SetVisible(Count, true));
    EXPECT_EQ(Line.Render(), "scan c: 5 o: ");
    ASSERT_TRUE(Line.Clear(Optional));
    EXPECT_EQ(Line.Render(), "scan c: 5");
    Line.ClearValues();
    Line.SetPrefix("write");
    EXPECT_EQ(Line.Render(), "write");
    ASSERT_TRUE(Line.Set(Optional, 8));
    EXPECT_EQ(Line.Render(), "write o: 8");
    Line.SetPrefix("");
    Line.ClearValues();
    EXPECT_TRUE(Line.Render().empty());
}

TEST_F(StatusLineTest, FormatsNumberSIBytesPercentageAndRateWithWordsUnit)
{
    ASSERT_TRUE(Line.Set(Line.Register("number", "Number", "n",
        StatusLine::Format::Number, "", 2), 12.345));
    ASSERT_TRUE(Line.Set(Line.Register("si", "SI", "s", StatusLine::Format::SI), 1500));
    ASSERT_TRUE(Line.Set(Line.Register("bytes", "Bytes", "b", StatusLine::Format::Bytes), 1536));
    ASSERT_TRUE(Line.Set(Line.Register("percent", "Percent", "p",
        StatusLine::Format::Percentage), 12.5));
    ASSERT_TRUE(Line.Set(Line.Register("rate", "Rate", "r",
        StatusLine::Format::Rate, "words"), 2000));
    EXPECT_EQ(Line.Render(), "n: 12.35 s: 1.5k b: 1.5 KiB p: 12.5% r: 2.0k words/s");
}

TEST_F(StatusLineTest, ScalingHandlesZeroNegativeThresholdsAndUnitChanges)
{
    const auto SI = Line.Register("si", "SI", "s", StatusLine::Format::SI);
    const auto Bytes = Line.Register("bytes", "Bytes", "b", StatusLine::Format::Bytes);
    const auto Rate = Line.Register("rate", "Rate", "r", StatusLine::Format::Rate);
    ASSERT_TRUE(Line.Set(SI, 0));
    ASSERT_TRUE(Line.Set(Bytes, 0));
    ASSERT_TRUE(Line.Set(Rate, 2));
    EXPECT_EQ(Line.Render(), "s: 0.0 b: 0.0 B r: 2.0/s");
    ASSERT_TRUE(Line.Set(SI, -1000000));
    ASSERT_TRUE(Line.Set(Bytes, 1048576));
    ASSERT_TRUE(Line.Set(Rate, 1000));
    ASSERT_TRUE(Line.SetUnit(Rate, "words"));
    EXPECT_EQ(Line.Render(), "s: -1.0M b: 1.0 MiB r: 1.0k words/s");
    ASSERT_TRUE(Line.SetUnit(Rate, ""));
    EXPECT_EQ(Line.Render(), "s: -1.0M b: 1.0 MiB r: 1.0k/s");
}

TEST_F(StatusLineTest, PrecisionIsConfigurableAndClamped)
{
    ASSERT_TRUE(Line.Set(Line.Register("integer", "Integer", "i",
        StatusLine::Format::Integer), 12.75));
    ASSERT_TRUE(Line.Set(Line.Register("number", "Number", "n",
        StatusLine::Format::Number, "", 0), 12.75));
    ASSERT_TRUE(Line.Set(Line.Register("clamped", "Clamped", "c",
        StatusLine::Format::Number, "", 100), 1.25));
    EXPECT_EQ(Line.Render(), "i: 13 n: 13 c: 1.250000000");
}

TEST_F(StatusLineTest, NonFiniteNumbersRenderAsUnavailable)
{
    for (const auto Format : {StatusLine::Format::Automatic, StatusLine::Format::Integer,
        StatusLine::Format::Number, StatusLine::Format::SI, StatusLine::Format::Bytes,
        StatusLine::Format::Percentage, StatusLine::Format::Rate, StatusLine::Format::Text})
    {
        std::ostringstream Sink;
        StatusLine Status(Sink, true, StatusLine::Labels::Compact,
            StatusLine::Mode::Lines, 200ms, [this] { return Time; });
        const auto Id = Status.Register("value", "Value", "v", Format);
        for (const double Value : {std::numeric_limits<double>::quiet_NaN(),
            std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity()})
        {
            ASSERT_TRUE(Status.Set(Id, Value));
            EXPECT_EQ(Status.Render(), Format == StatusLine::Format::Rate ? "v: n/a/s" : "v: n/a");
            EXPECT_TRUE(Status.Update(true));
        }
    }
}

TEST_F(StatusLineTest, ASCIIControlsIncludingEscapeCannotInjectLineBreaks)
{
    std::string Controls;
    for (int Byte = 0; Byte < 32; ++Byte) Controls.push_back(static_cast<char>(Byte));
    Controls.push_back(static_cast<char>(127));
    const auto Id = Line.Register("value", "Full\nName", "v\r\x1b",
        StatusLine::Format::Text, "u\t\x1b");
    Line.SetPrefix("phase\n\r\x1b");
    ASSERT_TRUE(Line.Set(Id, "a" + Controls + "z"));
    const std::string Expected = "phase    v  : a" + std::string(33, ' ') + "z u  ";
    EXPECT_EQ(Line.Render(), Expected);
    for (const unsigned char Byte : Line.Render())
        EXPECT_TRUE(Byte >= 0x20 && Byte != 0x7f);
    Line.SetMode(StatusLine::Mode::Lines);
    ASSERT_TRUE(Line.Update());
    EXPECT_EQ(Output.str(), Expected + "\n");
    Line.SetLabels(StatusLine::Labels::Full);
    EXPECT_EQ(Line.Render(), "phase    Full Name: a" + std::string(33, ' ') + "z u  ");
    Line.Message("log\n\r\t\x1b\x7f" "end");
    EXPECT_EQ(Output.str(), Expected + "\nlog     end\n");
}

TEST_F(StatusLineTest, FirstTextUpdateAtEpochZeroAndExact200MillisecondBoundary)
{
    const auto Id = Line.Register("state", "State", "s");
    ASSERT_TRUE(Line.Set(Id, std::string_view("ready")));
    ASSERT_TRUE(Line.Update());
    EXPECT_EQ(Output.str(), "\rs: ready");
    EXPECT_FALSE(Line.Update());
    Time += 199ms;
    ASSERT_TRUE(Line.Set(Id, std::string_view("done")));
    EXPECT_FALSE(Line.Update());
    EXPECT_EQ(Output.str(), "\rs: ready");
    Time += 1ms;
    EXPECT_TRUE(Line.Update());
    EXPECT_EQ(Output.str(), "\rs: ready\rs: done ");
    EXPECT_FALSE(Line.Update());
}

TEST_F(StatusLineTest, ForcedUpdatesBypassThrottleAndResetItsBoundary)
{
    ASSERT_TRUE(Line.Set(Line.Register("value", "Value", "v"), 1));
    ASSERT_TRUE(Line.Update());
    Time += 50ms;
    EXPECT_TRUE(Line.Update(true));
    Time += 199ms;
    EXPECT_FALSE(Line.Update());
    Time += 1ms;
    EXPECT_TRUE(Line.Update());
    EXPECT_EQ(Output.str(), "\rv: 1\rv: 1\rv: 1");
}

TEST_F(StatusLineTest, PhasePrefixLabelAndVisibilityChangesForceImmediateUpdate)
{
    const auto Id = Line.Register("value", "Value", "v");
    ASSERT_TRUE(Line.Set(Id, 1));
    Line.SetPrefix("scan");
    ASSERT_TRUE(Line.Update());
    Line.SetPrefix("write");
    EXPECT_TRUE(Line.Update());
    Line.SetPrefix("write");
    EXPECT_FALSE(Line.Update());
    Line.SetLabels(StatusLine::Labels::Full);
    EXPECT_TRUE(Line.Update());
    Line.SetLabels(StatusLine::Labels::Full);
    EXPECT_FALSE(Line.Update());
    ASSERT_TRUE(Line.SetVisible(Id, false));
    EXPECT_TRUE(Line.Update());
    ASSERT_TRUE(Line.SetVisible(Id, false));
    EXPECT_FALSE(Line.Update());
    ASSERT_TRUE(Line.SetVisible(Id, true));
    EXPECT_TRUE(Line.Update());
    EXPECT_EQ(Output.str(), "\rscan v: 1\rwrite v: 1\rwrite Value: 1\rwrite         \rwrite Value: 1");
}

TEST_F(StatusLineTest, ConfigurableIntervalUsesFakeClockAndClampsNegativeToZero)
{
    ASSERT_TRUE(Line.Set(Line.Register("value", "Value", "v"), 1));
    Line.SetInterval(500ms);
    ASSERT_TRUE(Line.Update());
    Time += 499ms;
    EXPECT_FALSE(Line.Update());
    Time += 1ms;
    EXPECT_TRUE(Line.Update());
    Line.SetInterval(0ms);
    EXPECT_TRUE(Line.Update());
    Line.SetInterval(-1ms);
    EXPECT_TRUE(Line.Update());
}

TEST_F(StatusLineTest, UpdatingModeUsesCarriageReturnClearsShortTailAndEndsOnce)
{
    const auto Id = Line.Register("value", "Value", "v");
    ASSERT_TRUE(Line.Set(Id, std::string_view("abcdef")));
    ASSERT_TRUE(Line.Update());
    ASSERT_TRUE(Line.Set(Id, std::string_view("x")));
    ASSERT_TRUE(Line.Update(true));
    EXPECT_EQ(Output.str(), "\rv: abcdef\rv: x     ");
    Line.End();
    Line.End();
    EXPECT_EQ(Output.str(), "\rv: abcdef\rv: x     \n");
    ASSERT_TRUE(Line.Update());
    EXPECT_EQ(Output.str(), "\rv: abcdef\rv: x     \n\rv: x");
}

TEST_F(StatusLineTest, LinesModeWritesNewlinesWithoutCarriageReturnsOrTailPadding)
{
    Line.SetMode(StatusLine::Mode::Lines);
    const auto Id = Line.Register("value", "Value", "v");
    ASSERT_TRUE(Line.Set(Id, std::string_view("abcdef")));
    ASSERT_TRUE(Line.Update());
    EXPECT_FALSE(Line.Update());
    ASSERT_TRUE(Line.Set(Id, std::string_view("x")));
    ASSERT_TRUE(Line.Update(true));
    Line.End();
    Line.End();
    EXPECT_EQ(Output.str(), "v: abcdef\nv: x\n");
}

TEST_F(StatusLineTest, ClearingAllContentErasesAnActiveUpdatingLine)
{
    const auto Id = Line.Register("value", "Value", "v");
    ASSERT_TRUE(Line.Set(Id, 1));
    ASSERT_TRUE(Line.Update());
    Line.ClearValues();
    ASSERT_TRUE(Line.Update(true));
    EXPECT_EQ(Output.str(), "\rv: 1\r    \r");
    Line.End();
    EXPECT_EQ(Output.str(), "\rv: 1\r    \r\n");
}

TEST_F(StatusLineTest, ModeSwitchEndsActiveLineAndForcesNewModeImmediately)
{
    ASSERT_TRUE(Line.Set(Line.Register("value", "Value", "v"), 1));
    ASSERT_TRUE(Line.Update());
    Line.SetMode(StatusLine::Mode::Updating);
    EXPECT_FALSE(Line.Update());
    EXPECT_EQ(Output.str(), "\rv: 1");
    Line.SetMode(StatusLine::Mode::Lines);
    EXPECT_EQ(Output.str(), "\rv: 1\n");
    ASSERT_TRUE(Line.Update());
    Line.SetMode(StatusLine::Mode::Updating);
    ASSERT_TRUE(Line.Update());
    Line.End();
    EXPECT_EQ(Output.str(), "\rv: 1\nv: 1\n\rv: 1\n");
}

TEST_F(StatusLineTest, DisablingEndsActiveLineButRenderAndMessagesStillWork)
{
    ASSERT_TRUE(Line.Set(Line.Register("value", "Value", "v"), 1));
    ASSERT_TRUE(Line.Update());
    Line.SetEnabled(false);
    EXPECT_EQ(Output.str(), "\rv: 1\n");
    EXPECT_FALSE(Line.Update(true));
    EXPECT_EQ(Line.Render(), "v: 1");
    Line.Message("disabled log");
    Line.SetEnabled(false);
    EXPECT_EQ(Output.str(), "\rv: 1\ndisabled log\n");
    Line.SetEnabled(true);
    ASSERT_TRUE(Line.Update());
    Line.SetMode(StatusLine::Mode::Disabled);
    EXPECT_FALSE(Line.Update(true));
    EXPECT_EQ(Line.Render(), "v: 1");
    Line.Message("mode log");
    EXPECT_EQ(Output.str(), "\rv: 1\ndisabled log\n\rv: 1\nmode log\n");
    Line.SetMode(StatusLine::Mode::Lines);
    EXPECT_TRUE(Line.Update());
}

TEST_F(StatusLineTest, MessageEndsLiveLineAndNextUpdateStartsFresh)
{
    const auto Id = Line.Register("value", "Value", "v");
    ASSERT_TRUE(Line.Set(Id, std::string_view("long text")));
    ASSERT_TRUE(Line.Update());
    Line.Message("diagnostic");
    ASSERT_TRUE(Line.Set(Id, std::string_view("x")));
    ASSERT_TRUE(Line.Update());
    Line.End();
    EXPECT_EQ(Output.str(), "\rv: long text\ndiagnostic\n\rv: x\n");
}

TEST_F(StatusLineTest, SwitchingOutputEndsOldLineAndResetsWidthAndThrottle)
{
    // The non-owning replacement stream must outlive the status line.
    std::ostringstream Replacement;
    {
        StatusLine Status(Output, true, StatusLine::Labels::Compact,
            StatusLine::Mode::Updating, 200ms, [this] { return Time; });
        const auto Id = Status.Register("value", "Value", "v");
        ASSERT_TRUE(Status.Set(Id, std::string_view("long text")));
        ASSERT_TRUE(Status.Update());
        Status.SetOutput(Replacement);
        EXPECT_EQ(Output.str(), "\rv: long text\n");
        EXPECT_TRUE(Replacement.str().empty());
        ASSERT_TRUE(Status.Set(Id, std::string_view("x")));
        ASSERT_TRUE(Status.Update());
        EXPECT_EQ(Replacement.str(), "\rv: x");
    }
    EXPECT_EQ(Output.str(), "\rv: long text\n");
    EXPECT_EQ(Replacement.str(), "\rv: x\n");
}

TEST_F(StatusLineTest, DestructorEndsOnlyAnActiveUpdatingLine)
{
    for (const bool ExplicitEnd : {false, true})
    {
        std::ostringstream Sink;
        {
            StatusLine Status(Sink, true, StatusLine::Labels::Compact,
                StatusLine::Mode::Updating, 200ms, [this] { return Time; });
            ASSERT_TRUE(Status.Set(Status.Register("value", "Value", "v"), 1));
            ASSERT_TRUE(Status.Update());
            if (ExplicitEnd) Status.End();
        }
        EXPECT_EQ(Sink.str(), "\rv: 1\n");
    }
    std::ostringstream Sink;
    {
        StatusLine Status(Sink, true, StatusLine::Labels::Compact,
            StatusLine::Mode::Lines, 200ms, [this] { return Time; });
        ASSERT_TRUE(Status.Set(Status.Register("value", "Value", "v"), 1));
        ASSERT_TRUE(Status.Update());
    }
    EXPECT_EQ(Sink.str(), "v: 1\n");
}

TEST_F(StatusLineTest, InitiallyDisabledRenderWorksAndDestructorAddsNoNewline)
{
    std::ostringstream Sink;
    {
        StatusLine Status(Sink, false, StatusLine::Labels::Full,
            StatusLine::Mode::Updating, 200ms, [this] { return Time; });
        ASSERT_TRUE(Status.Set(Status.Register("value", "Value", "v"), 1));
        EXPECT_EQ(Status.Render(), "Value: 1");
        EXPECT_FALSE(Status.Update(true));
    }
    EXPECT_TRUE(Sink.str().empty());
}

TEST_F(StatusLineTest, OutputFailureReturnsFalseAndCleanupAndMessagesDoNotCrash)
{
    RejectingBuffer Buffer;
    std::ostream Broken(&Buffer);
    {
        StatusLine Status(Broken, true, StatusLine::Labels::Compact,
            StatusLine::Mode::Updating, 200ms, [this] { return Time; });
        ASSERT_TRUE(Status.Set(Status.Register("value", "Value", "v"), 1));
        EXPECT_FALSE(Status.Update());
        EXPECT_FALSE(Broken.good());
        EXPECT_EQ(Status.Render(), "v: 1");
        Status.End();
        Status.End();
        Status.Message("diagnostic");
        Status.SetMode(StatusLine::Mode::Lines);
        EXPECT_FALSE(Status.Update(true));
    }
    EXPECT_TRUE(Broken.fail());
}