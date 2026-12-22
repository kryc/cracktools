//
// Wordlist
//

#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "StatusLine.hpp"
#include "UnsafeBuffer.hpp"
#include "Util.hpp"
#include "Wordlist.hpp"

#define ARGCHECK() \
    if (argc <= i + 1) \
    { \
        std::cerr << "No value specified for " << Arg << std::endl; \
        return 1; \
    }

namespace
{

const std::string HELP_STRING = R"(
Usage: wordlist [options] <operation> <files...>

Operations: union, difference, intersection, symmetric-difference,
            lower, upper, title, clean

Options:
    --output, -o <file>    Write to a file, with updating status on stderr.
    --threads, -t <count>  Worker count (default: hardware concurrency).
    --include-comments    Keep lines starting with '#'.
    --encoding <name>     ascii, utf8, or utf-8 (byte-preserving ASCII processing).
    --verbose             Print processing summaries to stderr.
    --help, -h            Display this help.
    --                    Treat remaining arguments as positional values.

Reads regular files in parallel; keeps unique decoded words. Difference removes
all later files from the first. Symmetric difference uses odd file membership.
Comments are checked before decoding; valid hex aliases compare as the same word.
ASCII casing only; other bytes are preserved. Unicode/ICU support is a TODO.
Clean converts possessives before hyphen then space expansion, joined before parts,
and removes empty words and single non-lowercase characters; no transliteration.
All operations deduplicate by default and preserve first-occurrence input order.
Union/symmetric difference follow file argument order; intersection/difference
keep surviving first-file order. Transforms follow input lines across files and
generated candidate order, keeping the first transformed occurrence globally.
Output uses project-standard $HEX[] escaping without changing that order.
Printable UTF-8 is retained; colons, trailing whitespace and hex-looking words
are escaped. Empty words are written as blank lines.
Set operations retain mapped word views, interpreting hex pairs on demand.
Difference indexes only the first file and scans later files without retaining them.
The view index must still fit in RAM. Do not modify input files.
)";

}

int
main(
    int argc,
    const char* argv[]
)
{
    // Parse the command line arguments.
    const auto Args = cracktools::ParseArgv(argv, argc);
    Wordlist::Options Settings;
    std::optional<Wordlist::Operation> Action;
    std::vector<std::filesystem::path> Files;
    std::filesystem::path OutputFile;
    bool Verbose = false;
    bool PositionalOnly = false;

    for (int i = 1; i < argc; i++)
    {
        const std::string_view Arg = Args[i];
        if (!PositionalOnly && Arg == "--")
        {
            PositionalOnly = true;
        }
        else if (!PositionalOnly && (Arg == "--output" || Arg == "-o"))
        {
            ARGCHECK();
            OutputFile = Args[++i];
            if (OutputFile.empty())
            {
                std::cerr << "Output file must not be empty." << std::endl;
                return 1;
            }
        }
        else if (!PositionalOnly && (Arg == "--threads" || Arg == "-t"))
        {
            ARGCHECK();
            const std::string_view Value = Args[++i];
            const auto Count = Util::TryParseNumber<size_t>(Value);
            if (!Count || *Count == 0)
            {
                std::cerr << "Thread count must be a positive integer." << std::endl;
                return 1;
            }
            Settings.Threads = *Count;
        }
        else if (!PositionalOnly && Arg == "--encoding")
        {
            ARGCHECK();
            const std::string_view Value = Args[++i];
            if (Value != "ascii" && Value != "utf8" && Value != "utf-8")
            {
                std::cerr << "Unsupported encoding: " << Value
                    << ". Unicode/ICU support is a TODO." << std::endl;
                return 1;
            }
        }
        else if (!PositionalOnly && Arg == "--include-comments")
        {
            Settings.IncludeComments = true;
        }
        else if (!PositionalOnly && Arg == "--verbose")
        {
            Verbose = true;
        }
        else if (!PositionalOnly && (Arg == "--help" || Arg == "-h"))
        {
            std::cout << HELP_STRING;
            return 0;
        }
        else if (!PositionalOnly && Arg.starts_with('-'))
        {
            std::cerr << "Unknown option: " << Arg << std::endl;
            return 1;
        }
        else if (!Action)
        {
            Action = Wordlist::ParseOperation(Arg);
            if (!Action)
            {
                std::cerr << "Unknown operation: " << Arg << std::endl << HELP_STRING;
                return 1;
            }
        }
        else
        {
            Files.emplace_back(Arg);
        }
    }

    // Validate the required operation and input files.
    if (!Action || Files.empty())
    {
        std::cerr << HELP_STRING;
        return 1;
    }
    Settings.Action = *Action;

    std::ofstream OutputStream;
    std::ostream* Output = &std::cout;
    if (!OutputFile.empty())
    {
        std::error_code PathError;
        const bool OutputExists = std::filesystem::exists(OutputFile, PathError);
        if (PathError)
        {
            std::cerr << "Unable to check output file: " << PathError.message() << std::endl;
            return 1;
        }
        // Validate inputs before opening/truncating output. equivalent follows
        // symlinks and also detects hard links, including aliases of later inputs.
        for (const auto& File : Files)
        {
            if (!std::filesystem::is_regular_file(File, PathError) || PathError)
            {
                std::cerr << "Unable to access regular input file: " << File << std::endl;
                return 1;
            }
            if (OutputExists)
            {
                const bool SameFile = std::filesystem::equivalent(File, OutputFile, PathError);
                if (PathError)
                {
                    std::cerr << "Unable to check output file: " << PathError.message() << std::endl;
                    return 1;
                }
                if (SameFile)
                {
                    std::cerr << "Input and output must be different files." << std::endl;
                    return 1;
                }
            }
        }
        OutputStream.open(OutputFile, std::ios::out | std::ios::binary);
        if (!OutputStream.is_open())
        {
            std::cerr << "Unable to open output file: " << OutputFile << std::endl;
            return 1;
        }
        Output = &OutputStream;
    }

    // Process the word lists and write the results to the selected destination.
    if (Verbose)
    {
        for (const auto& File : Files)
        {
            std::cerr << "Reading file: " << File << std::endl;
        }
        std::cerr << "Processing " << Files.size() << " files using "
            << (Settings.Threads == 0 ? "automatic" : std::to_string(Settings.Threads))
            << " worker count." << std::endl;
    }

    cracktools::StatusLine Status(std::cerr, !OutputFile.empty(),
        cracktools::StatusLine::Labels::Full);
    const auto CompletedField = Status.Register("completed", "Completed", "#",
        cracktools::StatusLine::Format::Integer);
    const auto TotalField = Status.Register("total", "Total", "T",
        cracktools::StatusLine::Format::Integer);
    const auto ProgressField = Status.Register("progress", "Progress", "P",
        cracktools::StatusLine::Format::Percentage, {}, 0);
    const auto WrittenField = Status.Register("written", "Written", "W",
        cracktools::StatusLine::Format::Integer, "words");
    size_t Written = 0;
    std::optional<Wordlist::Stage> LastStage;
    Wordlist::Progress Progress;
    if (!OutputFile.empty())
    {
        Progress = [&](const Wordlist::ProgressInfo& Info)
        {
            const bool Force = !LastStage || *LastStage != Info.Phase || Info.Completed == Info.Total;
            LastStage = Info.Phase;
            std::string_view Label;
            std::string_view Units;
            switch (Info.Phase)
            {
                case Wordlist::Stage::Mapping: Label = "Mapping input:"; Units = "files"; break;
                case Wordlist::Stage::Reading: Label = "Reading input:"; Units = "chunks"; break;
                case Wordlist::Stage::Reducing: Label = "Reducing/sorting:"; Units = "partitions"; break;
                case Wordlist::Stage::Indexing: Label = "Indexing base:"; Units = "partitions"; break;
                case Wordlist::Stage::Subtracting: Label = "Subtracting input:"; Units = "chunks"; break;
                case Wordlist::Stage::Writing:
                    Label = "Writing:";
                    Units = "words";
                    Written = Info.Completed;
                    Status.Set(WrittenField, Written);
                    break;
            }
            const size_t Percent = Info.Total == 0 ? 100 : static_cast<size_t>(
                static_cast<long double>(Info.Completed) * 100 / Info.Total);
            Status.SetPrefix(Label);
            Status.SetUnit(CompletedField, Units);
            Status.SetUnit(TotalField, Units);
            Status.Set(CompletedField, Info.Completed);
            Status.Set(TotalField, Info.Total);
            Status.Set(ProgressField, Percent);
            Status.Update(Force);
        };
    }

    std::string Error;
    const bool Success = Wordlist::Process(Files, Settings, *Output, Error, Progress);
    if (OutputStream.is_open()) OutputStream.close();
    if (!Success)
    {
        Status.End();
        std::cerr << Error << std::endl;
        return 1;
    }
    if (!Output->good())
    {
        Status.End();
        std::cerr << "Unable to close wordlist output: " << OutputFile << std::endl;
        return 1;
    }
    if (!OutputFile.empty())
    {
        Status.ClearValues();
        Status.SetPrefix("Done:");
        Status.Set(WrittenField, Written);
        Status.Update(true);
        Status.End();
    }
    else if (Verbose)
    {
        std::cerr << "Done." << std::endl;
    }

    return 0;
}