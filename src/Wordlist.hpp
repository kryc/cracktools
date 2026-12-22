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

enum class Stage { Mapping, Reading, Reducing, Writing, Indexing, Subtracting };

struct ProgressInfo
{
    Stage Phase;
    size_t Completed;
    size_t Total;
};

// Called only on the Process calling thread. Mapping counts files, Reading counts
// chunk passes, Indexing/Reducing count partitions, Subtracting counts scanned
// chunks, and Writing counts output words.
using Progress = std::function<void(const ProgressInfo&)>;

std::optional<Operation> ParseOperation(std::string_view Name);

// In-memory indexes of regular files. Set operations borrow mapped words, including
// hex wrappers; transformations own newly generated words. Difference indexes only
// the first file and scans subtraction files without retaining their words.
// All modes deduplicate by default and preserve first occurrence, not lexical order.
// Union/parity scan files in argument order; intersection/difference emit survivors
// in first-file order. Set output rescans source mappings without a second order index.
// Transformations use input-line order across files, then generated-candidate order;
// global deduplication keeps the first transformed occurrence. Clean converts a
// trailing possessive before hyphen then space expansion (joined before split parts).
// Comments are skipped before decoding; valid plain/hex aliases compare identically.
// Inputs must not change during the call; mappings remain alive through output.
// ASCII casing only; other bytes are preserved. Output uses Util::Hexlify rules.
// TODO(ICU): Unicode decoding, case mapping/titlecasing, and transliteration.
// On failure, Error describes the problem. Output may be partial on write errors.
[[nodiscard]] bool Process(std::span<const std::filesystem::path> Files,
    const Options& Settings, std::ostream& Output, std::string& Error,
    const Progress& Report = {});

}

#endif