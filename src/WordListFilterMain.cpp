//
//  WordListFilterMain.cpp
//  WordListFilter
//
//  Created by Kryc on 07/12/2025.
//  Copyright © 2025 Kryc. All rights reserved.
//

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <streambuf>
#include <string>
#include <string_view>
#include <sys/stat.h>

#include "LineReader.hpp"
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
    const size_t Min = 1,
    const size_t Max = std::numeric_limits<size_t>::max(),
    const bool PrintableOnly = false,
    const bool ASCIIOnly = false,
    const bool StripEmails = false,
    const bool StripHashes = false,
    const bool Unique = false,
    const bool NoHexlify = false,
    const bool Strip = false,
    const size_t Threads = 0
)
{
    if (Min > Max)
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

    WordListFilter::Options settings;
    settings.Min = Min;
    settings.Max = Max;
    settings.Threads = Threads;
    settings.PrintableOnly = PrintableOnly;
    settings.ASCIIOnly = ASCIIOnly;
    settings.StripEmails = StripEmails;
    settings.StripHashes = StripHashes;
    settings.Unique = Unique;
    settings.NoHexlify = NoHexlify;
    settings.Strip = Strip;
    WordListFilter::Statistics stats;
    std::string error;

    size_t processedBytes = 0;
    auto lastUpdate = std::chrono::steady_clock::time_point{};
    const auto ShowStatus = [&](const WordListFilter::Statistics& Stats,
                                size_t ProcessedBytes, size_t TotalBytes)
    {
        std::cerr << "\r#: " << Stats.Count;
        if (MappedInput)
        {
            const size_t Percent = TotalBytes == 0 ? 100 : static_cast<size_t>(
                static_cast<long double>(ProcessedBytes) * 100 / TotalBytes);
            std::cerr << " Bytes: " << ProcessedBytes << "/" << TotalBytes << "(" << Percent << "%)";
        }
        else std::cerr << " Bytes: " << ProcessedBytes;
        std::cerr << " <: " << Stats.Small << " >: " << Stats.Large
                  << " S: " << Stats.Stripped << " NP: " << Stats.Nonprintable
                  << " E: " << Stats.Emails << " H: " << Stats.Hashes
                  << " L: " << Stats.Lowered << " U: " << Stats.Unique
                  << " W: " << Stats.Written << std::flush;
    };
    WordListFilter::Progress progress;
    if (!OutputFile.empty())
    {
        progress = [&](const WordListFilter::Statistics& Stats,
                       size_t ProcessedBytes, size_t TotalBytes)
        {
            // The core invokes this only from its ordered writer, never workers.
            processedBytes = ProcessedBytes;
            const auto now = std::chrono::steady_clock::now();
            if (now - lastUpdate < std::chrono::milliseconds(200)) return;
            ShowStatus(Stats, ProcessedBytes, TotalBytes);
            lastUpdate = now;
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
    if (!OutputFile.empty())
    {
        ShowStatus(stats, processedBytes, MappedInput ? mapping.View().size() : 0);
        std::cerr << std::endl;
    }
    if (!success) std::cerr << "Filtering failed: " << error << std::endl;
    if (FlushFailed) std::cerr << "Unable to flush filter output." << std::endl;
    if (CloseFailed) std::cerr << "Unable to close filter output." << std::endl;
    return success && !FlushFailed && !CloseFailed ? 0 : 1;
}

int main(
	int argc,
	const char * argv[]
)
{
    auto args = cracktools::ParseArgv(argv, argc);
    std::string_view input_file, output_file;
    size_t min = 0;
    size_t max = std::numeric_limits<size_t>::max();
    size_t threads = 0;
    bool printable_only = false;
    bool ascii_only = false;
    bool unique = false;
    bool strip_emails = false;
    bool strip_hashes = false;
    bool no_hexlify = false;
    bool strip = false;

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
            min = Util::ParseNumber<size_t>(args[++i]);
        }
        else if (arg == "--max" || arg == "-M")
        {
            ARGCHECK();
            max = Util::ParseNumber<size_t>(args[++i]);
        }
        else if (arg == "--length" || arg == "-l")
        {
            ARGCHECK();
            const size_t length = Util::ParseNumber<size_t>(args[++i]);
            min = length;
            max = length;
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
            threads = *value;
        }
        else if (arg == "--emails" || arg == "-e")
        {
            strip_emails = true;
        }
        else if (arg == "--hashes" || arg == "-H")
        {
            strip_hashes = true;
        }
        else if (arg == "--printable" || arg == "-p")
        {
            printable_only = true;
        }
        else if (arg == "--ascii" || arg == "-a")
        {
            ascii_only = true;
        }
        else if (arg == "--strip" || arg == "-s")
        {
            strip = true;
        }
        else if (arg == "--unique" || arg == "-u")
        {
            unique = true;
        }
        else if (arg == "--no-hexlify" || arg == "-x")
        {
            no_hexlify = true;
        }
        else if (arg == "--help" || arg == "-h")
        {
            std::cout << "Usage: " << args[0] << " [options] [input_file]" << std::endl;
            std::cout << "Options:" << std::endl;
            std::cout << "  --output, -o <file>  Specify the output file" << std::endl;
            std::cout << "  --min, -m <#>        Specify the minimum number of bytes" << std::endl;
            std::cout << "  --max, -M <#>        Specify the maximum number of bytes" << std::endl;
            std::cout << "  --length, -l <#>     Specify the exact number of bytes" << std::endl;
            std::cout << "  --threads, -t <#>    Positive worker count (default: hardware concurrency; maximum: 64)" << std::endl;
            std::cout << "  --printable, -p      Only include lines with printable UTF-8 characters" << std::endl;
            std::cout << "  --ascii, -a          Only include lines with printable ASCII characters" << std::endl;
            std::cout << "  --emails, -e         Remove lines that are valid email addresses" << std::endl;
            std::cout << "  --hashes, -H         Remove lines that are valid hashes" << std::endl;
            std::cout << "  --strip, -s          Strip leading and trailing whitespace from lines" << std::endl;
            std::cout << "  --unique, -u         Remove adjacent duplicate retained lines" << std::endl;
            std::cout << "  --no-hexlify, -x     Do not output hexlified words" << std::endl;
            std::cout << "  --help, -h           Show this help message" << std::endl;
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

    return WordlistFilter(input_file, output_file, min, max, printable_only, ascii_only,
        strip_emails, strip_hashes, unique, no_hexlify, strip, threads);
}