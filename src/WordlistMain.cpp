//
// Wordlist
//

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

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
ASCII casing only; other bytes are preserved. Unicode/ICU support is a TODO.
Clean converts possessives, replaces hyphens/spaces with joined and split forms,
and removes empty words and single non-lowercase characters; no transliteration.
Output uses project-standard $HEX[] escaping and is sorted after escaping.
Printable UTF-8 is retained; colons, trailing whitespace and hex-looking words
are escaped. Empty words are written as blank lines.
All records and sorted results must fit in RAM. Do not modify input files.
)";

class StatusLine
{
public:
    explicit StatusLine(bool Enabled) : m_Enabled(Enabled) {}
    ~StatusLine() { End(); }

    void Update(const std::string_view Message, bool Force = false)
    {
        if (!m_Enabled) return;
        const auto Now = std::chrono::steady_clock::now();
        if (!Force && Now - m_LastUpdate < std::chrono::milliseconds(200)) return;
        std::cerr << '\r' << Message;
        if (Message.size() < m_Width) std::cerr << std::string(m_Width - Message.size(), ' ');
        std::cerr << std::flush;
        m_Width = Message.size();
        m_LastUpdate = Now;
        m_Active = true;
    }

    void End()
    {
        if (m_Active)
        {
            std::cerr << std::endl;
            m_Active = false;
        }
    }

private:
    bool m_Enabled;
    bool m_Active = false;
    size_t m_Width = 0;
    std::chrono::steady_clock::time_point m_LastUpdate;
};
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

    StatusLine Status(!OutputFile.empty());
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
                case Wordlist::Stage::Mapping: Label = "Mapping input"; Units = "files"; break;
                case Wordlist::Stage::Reading: Label = "Reading input"; Units = "chunks"; break;
                case Wordlist::Stage::Reducing: Label = "Reducing/sorting"; Units = "partitions"; break;
                case Wordlist::Stage::Writing:
                    Label = "Writing";
                    Units = "words";
                    Written = Info.Completed;
                    break;
            }
            const size_t Percent = Info.Total == 0 ? 100 : static_cast<size_t>(
                static_cast<long double>(Info.Completed) * 100 / Info.Total);
            Status.Update(std::string(Label) + ": " + std::to_string(Info.Completed) + "/"
                + std::to_string(Info.Total) + " " + std::string(Units) + " ("
                + std::to_string(Percent) + "%)", Force);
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
        Status.Update("Done: " + std::to_string(Written) + " words written.", true);
        Status.End();
    }
    else if (Verbose)
    {
        std::cerr << "Done." << std::endl;
    }

    return 0;
}