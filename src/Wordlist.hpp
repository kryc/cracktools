#ifndef Wordlist_hpp
#define Wordlist_hpp

#include <filesystem>
#include <functional>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>

namespace Wordlist
{

enum class Operation
{
    Union, Difference, Intersection, SymmetricDifference, Lower, Upper, Title, Clean
};

struct Options
{
    Operation Action = Operation::Union;
    // Zero selects hardware concurrency (with a fallback of one worker).
    size_t Threads = 0;
    bool IncludeComments = false;
};

enum class Stage { Mapping, Reading, Reducing, Writing };

struct ProgressInfo
{
    Stage Phase;
    size_t Completed;
    size_t Total;
};

// Called only on the Process calling thread. Mapping counts files, Reading counts
// chunks, Reducing counts partitions, and Writing counts output words.
using Progress = std::function<void(const ProgressInfo&)>;

std::optional<Operation> ParseOperation(std::string_view Name);

// In-memory processing of regular files. Inputs must not change during the call.
// ASCII casing only; other bytes are preserved. Output uses Util::Hexlify rules.
// TODO(ICU): Unicode decoding, case mapping/titlecasing, and transliteration.
// On failure, Error describes the problem. Output may be partial on write errors.
[[nodiscard]] bool Process(std::span<const std::filesystem::path> Files,
    const Options& Settings, std::ostream& Output, std::string& Error,
    const Progress& Report = {});

}

#endif