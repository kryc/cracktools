#include "StatusLine.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <locale>
#include <sstream>
#include <utility>

namespace cracktools
{
StatusLine::StatusLine(std::ostream& Output, bool Enabled, Labels DisplayLabels,
    Mode DisplayMode, std::chrono::milliseconds Interval, Now Time)
    : m_Output(&Output), m_Enabled(Enabled), m_Labels(DisplayLabels), m_Mode(DisplayMode),
      m_Interval(std::max(Interval, std::chrono::milliseconds::zero())),
      m_Now(Time ? std::move(Time) : Now([] { return Clock::now(); })) {}

StatusLine::~StatusLine() { End(); }

StatusLine::FieldId StatusLine::Register(std::string_view Key, std::string_view FullName,
    std::string_view Abbreviation, Format DisplayFormat, std::string_view Unit, unsigned Precision)
{
    if (Key.empty()) return InvalidField;
    auto [Entry, Inserted] = m_Fields.try_emplace(std::string(Key), Field{
        std::string(FullName.empty() ? Key : FullName), std::string(Abbreviation),
        std::string(Unit), DisplayFormat, std::min(Precision, 9u), true, {}, m_Order.size()});
    if (!Inserted) return InvalidField;
    m_Order.push_back(&Entry->second);
    return m_Order.size() - 1;
}

StatusLine::FieldId StatusLine::Find(std::string_view Key) const
{
    const auto Entry = m_Fields.find(Key);
    if (Entry == m_Fields.end()) return InvalidField;
    return Entry->second.Id;
}

bool StatusLine::SetValue(FieldId Id, Value NewValue)
{
    if (Id >= m_Order.size()) return false;
    m_Order[Id]->Current = std::move(NewValue);
    return true;
}

bool StatusLine::Set(FieldId Id, std::string_view Text) { return SetValue(Id, std::string(Text)); }
bool StatusLine::Set(FieldId Id, double Number) { return SetValue(Id, Number); }

bool StatusLine::SetVisible(FieldId Id, bool Visible)
{
    if (Id >= m_Order.size()) return false;
    if (m_Order[Id]->Visible != Visible) m_ForceNext = true;
    m_Order[Id]->Visible = Visible;
    return true;
}

bool StatusLine::SetUnit(FieldId Id, std::string_view Unit)
{
    if (Id >= m_Order.size()) return false;
    if (m_Order[Id]->Unit != Unit) m_Order[Id]->Unit = Unit;
    return true;
}

bool StatusLine::Clear(FieldId Id) { return SetValue(Id, std::monostate{}); }
void StatusLine::ClearValues() { for (auto* Field : m_Order) Field->Current = std::monostate{}; }

void StatusLine::SetPrefix(std::string_view Prefix)
{
    if (m_Prefix != Prefix) { m_Prefix = Prefix; m_ForceNext = true; }
}

void StatusLine::SetLabels(Labels DisplayLabels)
{
    if (m_Labels != DisplayLabels) { m_Labels = DisplayLabels; m_ForceNext = true; }
}

void StatusLine::SetMode(Mode DisplayMode)
{
    if (m_Mode != DisplayMode) { End(); m_Mode = DisplayMode; m_ForceNext = true; }
}

void StatusLine::SetEnabled(bool Enabled)
{
    if (!Enabled) End();
    if (m_Enabled != Enabled) m_ForceNext = true;
    m_Enabled = Enabled;
}

void StatusLine::SetOutput(std::ostream& Output)
{
    End();
    m_Output = &Output;
    m_ForceNext = true;
}

void StatusLine::SetInterval(std::chrono::milliseconds Interval)
{
    m_Interval = std::max(Interval, std::chrono::milliseconds::zero());
}

std::string StatusLine::SafeText(std::string_view Text)
{
    std::string Result;
    Result.reserve(Text.size());
    for (const unsigned char Byte : Text)
        Result.push_back(Byte < 0x20 || Byte == 0x7f ? ' ' : static_cast<char>(Byte));
    return Result;
}

std::string StatusLine::FormatValue(const Field& Metric) const
{
    if (const auto* Text = std::get_if<std::string>(&Metric.Current)) return SafeText(*Text);
    const auto* Unsigned = std::get_if<uint64_t>(&Metric.Current);
    const auto* Signed = std::get_if<int64_t>(&Metric.Current);
    const auto* Floating = std::get_if<double>(&Metric.Current);
    if (!Unsigned && !Signed && !Floating) return {};
    if (Metric.DisplayFormat == Format::Automatic || Metric.DisplayFormat == Format::Integer
        || Metric.DisplayFormat == Format::Text)
    {
        if (Unsigned) return std::to_string(*Unsigned);
        if (Signed) return std::to_string(*Signed);
    }
    long double Number = Unsigned ? static_cast<long double>(*Unsigned)
        : Signed ? static_cast<long double>(*Signed) : static_cast<long double>(*Floating);
    if (!std::isfinite(Number)) return "n/a";
    std::string_view Suffix;
    if (Metric.DisplayFormat == Format::SI || Metric.DisplayFormat == Format::Rate
        || Metric.DisplayFormat == Format::Bytes)
    {
        constexpr std::array<std::string_view, 7> Decimal = {"", "k", "M", "G", "T", "P", "E"};
        constexpr std::array<std::string_view, 7> Binary = {"B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB"};
        const bool Bytes = Metric.DisplayFormat == Format::Bytes;
        const long double Base = Bytes ? 1024 : 1000;
        size_t Scale = 0;
        while (std::fabs(Number) >= Base && Scale < 6) { Number /= Base; ++Scale; }
        Suffix = Bytes ? Binary[Scale] : Decimal[Scale];
    }
    std::ostringstream Stream;
    Stream.imbue(std::locale::classic());
    Stream << std::fixed << std::setprecision(Metric.DisplayFormat == Format::Integer ? 0 : Metric.Precision) << Number;
    if (Metric.DisplayFormat == Format::Bytes) Stream << ' ';
    Stream << Suffix;
    if (Metric.DisplayFormat == Format::Percentage) Stream << '%';
    return Stream.str();
}

std::string StatusLine::Render() const
{
    std::string Result = SafeText(m_Prefix);
    for (const auto* Metric : m_Order)
    {
        if (!Metric->Visible || std::holds_alternative<std::monostate>(Metric->Current)) continue;
        if (!Result.empty()) Result += ' ';
        const auto& Label = m_Labels == Labels::Full || Metric->Abbreviation.empty()
            ? Metric->FullName : Metric->Abbreviation;
        if (!Label.empty()) { Result += SafeText(Label); Result += ": "; }
        Result += FormatValue(*Metric);
        if (!Metric->Unit.empty())
        {
            Result += ' ';
            Result += SafeText(Metric->Unit);
        }
        if (Metric->DisplayFormat == Format::Rate) Result += "/s";
    }
    return Result;
}

bool StatusLine::Update(bool Force)
{
    if (!m_Enabled || m_Mode == Mode::Disabled) return false;
    const auto Time = m_Now();
    if (!Force && !m_ForceNext && m_LastUpdate && Time - *m_LastUpdate < m_Interval) return false;
    const std::string Line = Render();
    if (Line.empty())
    {
        if (m_Mode != Mode::Updating || !m_Active) return false;
        *m_Output << '\r' << std::string(m_Width, ' ') << '\r';
        m_Output->flush();
        m_Width = 0;
        m_LastUpdate = Time;
        m_ForceNext = false;
        return m_Output->good();
    }
    if (m_Mode == Mode::Updating)
    {
        *m_Output << '\r' << Line;
        // Clear old tails with spaces; no ANSI/terminal capability assumptions.
        if (Line.size() < m_Width) *m_Output << std::string(m_Width - Line.size(), ' ');
        m_Width = Line.size();
        m_Active = true;
    }
    else *m_Output << Line << '\n';
    m_Output->flush();
    m_LastUpdate = Time;
    m_ForceNext = false;
    return m_Output->good();
}

void StatusLine::End()
{
    if (m_Active) { *m_Output << '\n'; m_Output->flush(); }
    m_Active = false;
    m_Width = 0;
    m_LastUpdate.reset();
    m_ForceNext = true;
}

void StatusLine::Message(std::string_view Text)
{
    End();
    *m_Output << SafeText(Text) << '\n';
    m_Output->flush();
}
}