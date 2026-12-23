//
//  WordListFilterMain.cpp
//  WordListFilter
//
//  Created by Kryc on 07/12/2025.
//  Copyright © 2025 Kryc. All rights reserved.
//

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <streambuf>
#include <string>
#include <string_view>
#include <sys/stat.h>

#include "LineReader.hpp"
#include "StatusLine.hpp"
#include "Util.hpp"
#include "UnsafeBuffer.hpp"
#include "WordlistFilter.hpp"

#define ARGCHECK() \
    if (argc <= i + 1) \
    { \
        std::cerr << "No value specified for " << arg << std::endl; \
        return 1; \
    }

namespace
{
// Adapt the core's ostream interface to buffered stdio, allowing explicit
// fflush/fclose error checks rather than relying on an ofstream destructor.
class FilterOutputBuffer : public std::streambuf
{
public:
    explicit FilterOutputBuffer(FILE* File) : m_File(File) {}

protected:
    std::streamsize xsputn(const char* Data, std::streamsize Size) override
    {
        if (Size <= 0) return 0;
        // streambuf's xsputn contract supplies exactly Size readable bytes.
    #pragma clang unsafe_buffer_usage begin
        const size_t Written = std::fwrite(Data, 1, static_cast<size_t>(Size), m_File);
    #pragma clang unsafe_buffer_usage end
        return static_cast<std::streamsize>(Written);
    }

    int_type overflow(int_type Character) override
    {
        if (traits_type::eq_int_type(Character, traits_type::eof()))
            return traits_type::not_eof(Character);
        const char Byte = traits_type::to_char_type(Character);
        return std::fputc(static_cast<unsigned char>(Byte), m_File) != EOF
            ? Character : traits_type::eof();
    }

    int sync() override { return std::fflush(m_File) == 0 ? 0 : -1; }

private:
    FILE* m_File;
};
}

int
WordlistFilter(
    const std::string_view InputFile,
    const std::string_view OutputFile,
    const WordListFilter::Options& settings
)
{
    if (settings.Min > settings.Max)
    {
        std::cerr << "Minimum length must not exceed maximum length." << std::endl;
        return 1;
    }

    const std::filesystem::path InputPath{InputFile};
    const std::filesystem::path OutputPath{OutputFile};
    std::error_code PathError;
    bool MappedInput = false;
    if (!InputFile.empty())
    {
        const auto InputStatus = std::filesystem::status(InputPath, PathError);
        if (PathError || !std::filesystem::exists(InputStatus))
        {
            std::cerr << "Unable to access input file: " << InputFile;
            if (PathError) std::cerr << ": " << PathError.message();
            std::cerr << std::endl;
            return 1;
        }
        MappedInput = std::filesystem::is_regular_file(InputStatus);
    }

    // Check identity before any output is opened/truncated. equivalent follows
    // symlinks and detects hard links as well as identical path spellings.
    if (!InputFile.empty() && !OutputFile.empty())
    {
        const bool OutputExists = std::filesystem::exists(OutputPath, PathError);
        bool SameFile = false;
        if (!PathError && OutputExists)
            SameFile = std::filesystem::equivalent(InputPath, OutputPath, PathError);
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

    std::istream* input = &std::cin;
    std::ifstream infile;
    MmapLineReader mapping;
    if (MappedInput)
    {
        if (!mapping.SetInputFile(InputFile) || !mapping.Open())
        {
            std::cerr << "Error mapping input file: " << InputFile << std::endl;
            return 1;
        }
    }
    else if (!InputFile.empty())
    {
        infile.open(InputPath, std::ios::in | std::ios::binary);
        if (!infile.is_open())
        {
            std::cerr << "Error opening input file: " << InputFile << std::endl;
            return 1;
        }
        input = &infile;
    }

    // Also protect regular stdin redirected onto the named output file.
    if (!OutputFile.empty())
    {
        struct stat InputInfo {}, OutputInfo {};
        if (InputFile.empty() && fstat(fileno(stdin), &InputInfo) == 0
            && stat(OutputPath.c_str(), &OutputInfo) == 0
            && InputInfo.st_dev == OutputInfo.st_dev && InputInfo.st_ino == OutputInfo.st_ino)
        {
            std::cerr << "Input and output must be different files." << std::endl;
            return 1;
        }
    }

    FILE* output = stdout;
    if (!OutputFile.empty())
    {
        output = std::fopen(OutputPath.c_str(), "wb");
        if (!output)
        {
            std::cerr << "Error opening output file: " << OutputFile << std::endl;
            return 1;
        }
    }
    // No per-word flushing, including when stdout is a terminal. The core also
    // gathers ordered output into blocks before writing to this stream.
    if (std::setvbuf(output, nullptr, _IOFBF, 65536) != 0)
    {
        const bool CloseFailed = !OutputFile.empty() && std::fclose(output) != 0;
        std::cerr << "Unable to buffer filter output." << std::endl;
        if (CloseFailed) std::cerr << "Unable to close filter output." << std::endl;
        return 1;
    }
    FilterOutputBuffer buffer(output);
    std::ostream outstream(&buffer);

    WordListFilter::Statistics stats;
    std::string error;

    cracktools::StatusLine Status(std::cerr, !OutputFile.empty(),
        cracktools::StatusLine::Labels::Compact);
    using Format = cracktools::StatusLine::Format;
    const auto CountField = Status.Register("Count", "Processed", "#", Format::Integer);
    const auto ProcessedBytesField = Status.Register("ProcessedBytes", "Bytes", "Bytes", Format::Integer, "B");
    const auto TotalBytesField = Status.Register("TotalBytes", "Total", "Total", Format::Integer, "B");
    const auto ProgressField = Status.Register("Progress", "Progress", "P", Format::Percentage, {}, 0);
    const auto SmallField = Status.Register("Small", "Too short", "<", Format::Integer);
    const auto LargeField = Status.Register("Large", "Too long", ">", Format::Integer);
    const auto StrippedField = Status.Register("Stripped", "Stripped", "S", Format::Integer);
    const auto WhitespaceField = Status.Register("Whitespace", "Whitespace", "WS", Format::Integer);
    const auto NonprintableField = Status.Register("Nonprintable", "Nonprintable", "NP", Format::Integer);
    const auto EmailsField = Status.Register("Emails", "Emails", "E", Format::Integer);
    const auto HashesField = Status.Register("Hashes", "Hashes", "H", Format::Integer);
    const auto UnselectedField = Status.Register("Unselected", "Unselected", "NS", Format::Integer);
    const auto LoweredField = Status.Register("Lowered", "Hex normalized", "L", Format::Integer);
    const auto UniqueField = Status.Register("Unique", "Duplicates", "U", Format::Integer);
    const auto BelowCountField = Status.Register("BelowCount", "Below count", "C", Format::Integer);
    const auto WrittenField = Status.Register("Written", "Written", "W", Format::Integer);
    Status.SetVisible(TotalBytesField, MappedInput);
    Status.SetVisible(ProgressField, MappedInput);
    Status.SetVisible(WhitespaceField, settings.StripWhitespace);
    Status.SetVisible(UnselectedField, settings.HasPositiveFilters());
    Status.SetVisible(BelowCountField, settings.MinCount > 0);
    Status.SetPrefix("Filtering:");
    WordListFilter::Progress progress;
    if (!OutputFile.empty())
    {
        progress = [&](const WordListFilter::Statistics& Stats,
                       size_t ProcessedBytes, size_t TotalBytes)
        {
            // The core invokes this only from its ordered writer, never workers.
            Status.Set(CountField, Stats.Count);
            Status.Set(ProcessedBytesField, ProcessedBytes);
            if (MappedInput)
            {
                Status.Set(TotalBytesField, TotalBytes);
                const size_t Percent = TotalBytes == 0 ? 100 : static_cast<size_t>(
                    static_cast<long double>(ProcessedBytes) * 100 / TotalBytes);
                Status.Set(ProgressField, Percent);
            }
            Status.Set(SmallField, Stats.Small);
            Status.Set(LargeField, Stats.Large);
            Status.Set(StrippedField, Stats.Stripped);
            Status.Set(WhitespaceField, Stats.Whitespace);
            Status.Set(NonprintableField, Stats.Nonprintable);
            Status.Set(EmailsField, Stats.Emails);
            Status.Set(HashesField, Stats.Hashes);
            Status.Set(UnselectedField, Stats.Unselected);
            Status.Set(LoweredField, Stats.Lowered);
            Status.Set(UniqueField, Stats.Unique);
            Status.Set(BelowCountField, Stats.BelowCount);
            Status.Set(WrittenField, Stats.Written);
            Status.Update();
        };
    }

    // getline's sentry would otherwise flush tied cout (and synchronized stdout)
    // for every input line, defeating buffered CLI output when reading stdin.
    std::ostream* previousTie = input->tie(nullptr);
    const bool success = MappedInput
        ? WordListFilter::Filter(mapping.View(), settings, outstream, stats, error, progress)
        : WordListFilter::Filter(*input, settings, outstream, stats, error, progress);
    input->tie(previousTie);
    // Always attempt the final flush and close, including after core failure.
    const bool FlushFailed = std::fflush(output) != 0 || !outstream.good();
    // No later stream operation should address a closed stdio handle.
    outstream.rdbuf(nullptr);
    const bool CloseFailed = !OutputFile.empty() && std::fclose(output) != 0;
    const bool AllSuccess = success && !FlushFailed && !CloseFailed;
    if (!OutputFile.empty())
    {
        Status.SetPrefix(AllSuccess ? "Done:" : "Failed:");
        Status.Update(true);
        Status.End();
    }
    if (!success) Status.Message(std::string("Filtering failed: ") + error);
    if (FlushFailed) Status.Message("Unable to flush filter output.");
    if (CloseFailed) Status.Message("Unable to close filter output.");
    return AllSuccess ? 0 : 1;
}

int main(
	int argc,
	const char * argv[]
)
{
    auto args = cracktools::ParseArgv(argv, argc);
    std::string_view input_file, output_file;
    WordListFilter::Options settings;

    for (int i = 1; i < argc; i++)
    {
        const std::string_view arg = args[i];
        if (arg == "--output" || arg == "-o")
        {
            ARGCHECK();
            output_file = args[++i];
        }
        else if (arg == "--min" || arg == "-m")
        {
            ARGCHECK();
            settings.Min = Util::ParseNumber<size_t>(args[++i]);
        }
        else if (arg == "--max" || arg == "-M")
        {
            ARGCHECK();
            settings.Max = Util::ParseNumber<size_t>(args[++i]);
        }
        else if (arg == "--length" || arg == "-l")
        {
            ARGCHECK();
            const size_t length = Util::ParseNumber<size_t>(args[++i]);
            settings.Min = length;
            settings.Max = length;
        }
        else if (arg == "--count" || arg == "-c")
        {
            ARGCHECK();
            const auto value = Util::TryParseNumber<size_t>(args[++i]);
            if (!value || *value == 0)
            {
                std::cerr << "Count must be a positive integer." << std::endl;
                return 1;
            }
            settings.MinCount = *value;
        }
        else if (arg == "--threads" || arg == "-t")
        {
            ARGCHECK();
            const auto value = Util::TryParseNumber<size_t>(args[++i]);
            if (!value || *value == 0)
            {
                std::cerr << "Thread count must be a positive integer." << std::endl;
                return 1;
            }
            settings.Threads = *value;
        }
        else if (arg == "--emails" || arg == "-e")
        {
            settings.StripEmails = true;
        }
        else if (arg == "+e")
        {
            settings.KeepEmails = true;
        }
        else if (arg == "--hashes" || arg == "-H")
        {
            settings.StripHashes = true;
        }
        else if (arg == "+H")
        {
            settings.KeepHashes = true;
        }
        else if (arg == "--printable" || arg == "-p")
        {
            settings.PrintableOnly = true;
        }
        else if (arg == "--ascii" || arg == "-a")
        {
            settings.ASCIIOnly = true;
        }
        else if (arg == "--whitespace" || arg == "-w")
        {
            settings.StripWhitespace = true;
        }
        else if (arg == "+w")
        {
            settings.KeepWhitespace = true;
        }
        else if (arg == "--strip" || arg == "-s")
        {
            settings.Strip = true;
        }
        else if (arg == "--unique" || arg == "-u")
        {
            settings.Unique = true;
        }
        else if (arg == "--no-hexlify" || arg == "-x")
        {
            settings.NoHexlify = true;
        }
        else if (arg == "--help" || arg == "-h")
        {
            std::cout << "Usage: " << args[0] << " [options] [input_file]" << std::endl;
            std::cout << "Options:" << std::endl;
            std::cout << "  --output, -o <file>  Specify the output file" << std::endl;
            std::cout << "  --min, -m <#>        Specify the minimum number of bytes" << std::endl;
            std::cout << "  --max, -M <#>        Specify the maximum number of bytes" << std::endl;
            std::cout << "  --length, -l <#>     Specify the exact number of bytes" << std::endl;
            std::cout << "  --count, -c <#>      Only output lines that appear more than <#> times" << std::endl;
            std::cout << "  --threads, -t <#>    Positive worker count (default: hardware concurrency; maximum: 64)" << std::endl;
            std::cout << "  --printable, -p      Only include lines with printable UTF-8 characters" << std::endl;
            std::cout << "  --ascii, -a          Only include lines with printable ASCII characters" << std::endl;
            std::cout << "  --emails, -e         Remove lines that are valid email addresses" << std::endl;
            std::cout << "  +e                   Select likely email addresses" << std::endl;
            std::cout << "  --hashes, -H         Remove lines that are valid hashes" << std::endl;
            std::cout << "  +H                   Select lines that look like hashes" << std::endl;
            std::cout << "  +w                   Select words with leading or trailing ASCII whitespace before stripping" << std::endl;
            std::cout << "  --whitespace, -w     Remove words with leading or trailing ASCII whitespace before stripping" << std::endl;
            std::cout << "  --strip, -s          Strip leading and trailing whitespace from lines" << std::endl;
            std::cout << "  --unique, -u         Remove adjacent duplicate retained lines" << std::endl;
            std::cout << "  --no-hexlify, -x     Do not output hexlified words" << std::endl;
            std::cout << "  --help, -h           Show this help message" << std::endl;
            std::cout << "  When + filters are used, a word must match at least one of them and pass all other filters." << std::endl;
            return 0;
        }
        else if (input_file.empty())
        {
            input_file = arg;
        }
        else
        {
            std::cerr << "Unknown argument: " << arg << std::endl;
            return 1;
        }
    }

    return WordlistFilter(input_file, output_file, settings);
}