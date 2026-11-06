#ifndef StatusLine_hpp
#define StatusLine_hpp

#include <chrono>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

namespace cracktools
{
// Caller-owned, single-threaded metric registry and renderer. Worker counters
// should be aggregated into snapshots before calling Set()/Update(). No background
// thread, implicit TTY detection, or application-specific progress calculations.
class StatusLine
{
public:
    using FieldId = size_t;
    static constexpr FieldId InvalidField = std::numeric_limits<FieldId>::max();
    using Value = std::variant<std::monostate, uint64_t, int64_t, double, std::string>;
    using Clock = std::chrono::steady_clock;
    using Now = std::function<Clock::time_point()>;
    enum class Labels { Compact, Full };
    enum class Mode { Updating, Lines, Disabled };
    enum class Format { Automatic, Integer, Number, SI, Bytes, Percentage, Rate, Text };

    explicit StatusLine(std::ostream& Output = std::cerr, bool Enabled = true,
        Labels DisplayLabels = Labels::Compact, Mode DisplayMode = Mode::Updating,
        std::chrono::milliseconds Interval = std::chrono::milliseconds(200), Now Time = {});
    ~StatusLine();
    StatusLine(const StatusLine&) = delete;
    StatusLine& operator=(const StatusLine&) = delete;
    StatusLine(StatusLine&&) = delete;
    StatusLine& operator=(StatusLine&&) = delete;

    // Unique stable keys; rendering follows registration order, not map key order.
    // Duplicate/empty keys return InvalidField without altering the existing field.
    FieldId Register(std::string_view Key, std::string_view FullName,
        std::string_view Abbreviation, Format DisplayFormat = Format::Automatic,
        std::string_view Unit = {}, unsigned Precision = 1);
    FieldId Find(std::string_view Key) const;
    bool Set(FieldId Id, std::string_view Text);
    bool Set(FieldId Id, double Number);
    template <typename T> requires std::is_integral_v<T>
    bool Set(FieldId Id, T Number)
    {
        if constexpr (std::is_signed_v<T>) return SetValue(Id, int64_t(Number));
        else return SetValue(Id, uint64_t(Number));
    }
    template <typename T>
    bool Set(std::string_view Key, const T& NewValue) { return Set(Find(Key), NewValue); }
    bool SetVisible(FieldId Id, bool Visible);
    bool SetUnit(FieldId Id, std::string_view Unit);
    bool Clear(FieldId Id);
    void ClearValues();
    void SetPrefix(std::string_view Prefix);
    void SetLabels(Labels DisplayLabels);
    void SetMode(Mode DisplayMode);
    void SetEnabled(bool Enabled);
    // Non-owning stream: it must outlive StatusLine. End() the old stream first.
    void SetOutput(std::ostream& Output);
    void SetInterval(std::chrono::milliseconds Interval);
    std::string Render() const;
    // True only when a line was emitted. Throttle before any formatting work.
    bool Update(bool Force = false);
    void End();
    // End a live line before writing a diagnostic; logs still print when disabled.
    void Message(std::string_view Text);

private:
    struct Field
    {
        std::string FullName;
        std::string Abbreviation;
        std::string Unit;
        Format DisplayFormat;
        unsigned Precision;
        bool Visible = true;
        Value Current;
        FieldId Id;
    };
    bool SetValue(FieldId Id, Value NewValue);
    std::string FormatValue(const Field& Metric) const;
    static std::string SafeText(std::string_view Text);
    std::ostream* m_Output;
    bool m_Enabled;
    Labels m_Labels;
    Mode m_Mode;
    std::chrono::milliseconds m_Interval;
    Now m_Now;
    std::optional<Clock::time_point> m_LastUpdate;
    bool m_Active = false;
    bool m_ForceNext = true;
    size_t m_Width = 0;
    std::string m_Prefix;
    std::map<std::string, Field, std::less<>> m_Fields;
    // std::map nodes are stable, so these field handles survive later registrations.
    std::vector<Field*> m_Order;
};
}

#endif