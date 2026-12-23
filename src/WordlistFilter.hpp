#ifndef WordlistFilter_hpp
#define WordlistFilter_hpp

#include <cstddef>
#include <functional>
#include <istream>
#include <limits>
#include <ostream>
#include <string>
#include <string_view>

namespace WordListFilter
{
struct Options
{
    size_t Min = 0;
    size_t Max = std::numeric_limits<size_t>::max();
    size_t MinCount = 0; // When > 0, only output rows appearing more than MinCount times.
    size_t Threads = 0; // Hardware concurrency, with a fallback of one.
    bool PrintableOnly = false;
    bool ASCIIOnly = false;
    bool StripEmails = false;
    bool StripHashes = false;
    bool Unique = false;
    bool NoHexlify = false;
    bool Strip = false;
    bool StripWhitespace = false;
    bool KeepEmails = false;
    bool KeepHashes = false;
    bool KeepWhitespace = false;

    [[nodiscard]] bool HasPositiveFilters() const
    {
        return KeepEmails || KeepHashes || KeepWhitespace;
    }
};

struct Statistics
{
    size_t Count = 0;
    size_t Small = 0;
    size_t Large = 0;
    size_t Stripped = 0;
    size_t Whitespace = 0;
    size_t Nonprintable = 0;
    size_t Emails = 0;
    size_t Hashes = 0;
    size_t Unselected = 0;
    size_t Lowered = 0;
    size_t Unique = 0;
    size_t BelowCount = 0;
    size_t Written = 0;
};

// Called only by the ordered writer. TotalBytes is zero for streaming inputs.
using Progress = std::function<void(const Statistics&, size_t ProcessedBytes, size_t TotalBytes)>;

// Mapped input must remain alive/unmodified until this call returns. Splits on LF
// only, preserving existing CRLF and lone-CR behavior. Output remains in input order.
[[nodiscard]] bool Filter(std::string_view Input, const Options& Settings,
    std::ostream& Output, Statistics& Stats, std::string& Error, const Progress& Report = {});

// Streaming batches own their input; no worker references a reused reader buffer.
[[nodiscard]] bool Filter(std::istream& Input, const Options& Settings,
    std::ostream& Output, Statistics& Stats, std::string& Error, const Progress& Report = {});
}

#endif