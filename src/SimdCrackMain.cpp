//
//  main.cpp
//  SimdCrack
//
//  Created by Kryc on 13/09/2020.
//  Copyright © 2020 Kryc. All rights reserved.
//

#include <cmath>
#include <map>
#include <vector>
#include <cstdint>
#include <iostream>
#include <thread>
#include <mutex>
#include <atomic>
#include <string>
#include <filesystem>
#include <assert.h>
#include <gmpxx.h>

#include "Util.hpp"
#include "WordGenerator.hpp"
#include "DispatchQueue.hpp"
#include "SimdCrack.hpp"
#include "UnsafeBuffer.hpp"

// Define the help string as a global constant
const std::string HELP_STRING = R"(
Usage: simdcrack [options] <target>

Options:
  --outfile, -o <file>          Specify the output file for cracked hashes.
  --min <value>                 Set the minimum password length.
  --max <value>                 Set the maximum password length.
  --resume, -R <word>           Resume from a previous cracking session.
  --rules, -r <file>            Apply each rule in a rules file to every generated word.
  --blocksize, -b <value>       Set the block size for processing.
  --threads, -t <value>         Set the number of threads to use.
  --prefix, -f <string>         Add a prefix (or file of prefixes, one per line); may be repeated.
  --postfix, -a <string>        Add a postfix (or file of postfixes, one per line); may be repeated.
  --charset, -c <string>        Specify the character set to use.
  --extra, -e <string>          Add extra characters to the character set.
  --markov <file>               Use a Markov model file for word generation.
  --prob <value>                Set the minimum transition probability for Markov mode.
  --bitmask <value>             Set the bitmask size.
  --sha256                      Use the SHA-256 hash algorithm.
  --sha1                        Use the SHA-1 hash algorithm.
  --md5                         Use the MD5 hash algorithm.
  --md4                         Use the MD4 hash algorithm.
  --algorithm <name>            Specify the hash algorithm (e.g., sha256, sha1, md5, md4).
  --help                        Display this help message.

Positional Arguments:
  <target>                      The hash or target to crack.
)";

#define ARGCHECK() \
    if (argc <= i + 1) \
    { \
        std::cerr << "No value specified for " << arg << std::endl; \
        return 1; \
    }

int main(
	int argc,
	const char * argv[]
)
{	
	SimdCrack simdcrack;

	std::cerr << "SIMDCrack Hash Cracker" << std::endl;

	if (argc < 2)
	{
		std::cerr << "SIMD Lanes: " << SimdLanes() << std::endl;
		std::cout << HELP_STRING << std::endl;
		return 0;
	}

	// Parse the command line arguments
	auto args = cracktools::ParseArgv(argv, argc);

	for (int i = 1; i < argc; i++)
	{
		const std::string_view arg = args[i];
		if (arg == "--outfile" || arg == "-o")
		{
			ARGCHECK();
			simdcrack.SetOutFile(args[++i]);
		}
		else if (arg == "--min" || arg == "-m")
		{
			ARGCHECK();
			simdcrack.SetMin(Util::ParseNumber<size_t>(args[++i]));
		}
		else if (arg == "--max" || arg == "-M")
		{
			ARGCHECK();
			simdcrack.SetMax(Util::ParseNumber<size_t>(args[++i]));
		}
		else if (arg == "--resume" || arg == "-R")
		{
			ARGCHECK();
			simdcrack.SetResume(args[++i]);
		}
		else if (arg == "--rules" || arg == "-r")
		{
			ARGCHECK();
			simdcrack.SetRulesFile(args[++i]);
		}
		else if (arg == "--blocksize" || arg == "-b")
		{
			ARGCHECK();
			simdcrack.SetBlocksize(Util::ParseNumber<size_t>(args[++i]));
		}
		else if (arg == "--threads" || arg == "-t")
		{
			ARGCHECK();
			simdcrack.SetThreads(Util::ParseNumber<size_t>(args[++i]));
		}
		else if (arg == "--prefix" || arg == "-f")
		{
			ARGCHECK();
			simdcrack.AddPrefix(args[++i]);
		}
		else if (arg == "--postfix" || arg == "-a")
		{
			ARGCHECK();
			simdcrack.AddPostfix(args[++i]);
		}
		else if (arg == "--charset" || arg == "-c")
		{
			ARGCHECK();
			simdcrack.SetCharset(args[++i]);
		}
		else if (arg == "--extra" || arg == "-e")
		{
			ARGCHECK();
			simdcrack.SetExtra(args[++i]);
		}
		else if (arg == "--markov")
		{
			ARGCHECK();
			simdcrack.SetMarkovModel(args[++i]);
		}
		else if (arg == "--prob")
		{
			ARGCHECK();
			const auto parsed = Util::TryParseNumber<double>(args[++i]);
			if (!parsed.has_value() || !std::isfinite(*parsed) || *parsed < 0.0 || *parsed > 1.0)
			{
				std::cerr << "Invalid minimum probability (expected value in [0, 1]): " << args[i] << std::endl;
				return 1;
			}
			simdcrack.SetMinProbability(*parsed);
		}
		else if (arg == "--bitmask")
		{
			ARGCHECK();
			simdcrack.SetBitmaskSize(Util::ParseNumber<size_t>(args[++i]));
		}
		else if (arg == "--sha256")
		{
			simdcrack.SetAlgorithm(HashAlgorithmSHA256);
		}
		else if (arg == "--sha1")
		{
			simdcrack.SetAlgorithm(HashAlgorithmSHA1);
		}
		else if (arg == "--md5")
		{
			simdcrack.SetAlgorithm(HashAlgorithmMD5);
		}
		else if (arg == "--md4")
		{
			simdcrack.SetAlgorithm(HashAlgorithmMD4);
		}
		else if (arg == "--algorithm")
		{
			ARGCHECK();
			simdcrack.SetAlgorithm(ParseHashAlgorithm(args[++i].data()));
		}
		else if (arg == "--help")
		{
			std::cout << HELP_STRING << std::endl;
			return 0;
		}
		else if (arg.starts_with("--"))
        {
            std::cerr << "Unknown option " << arg << std::endl;
            return 1;
        }
		else
		{
			assert(arg[0] != '-');
			simdcrack.AddTarget(arg);
		}
	}

	//
	// Create the main dispatcher
	//
	auto mainDispatcher = dispatch::CreateAndEnterDispatcher(
		"main",
		dispatch::bind(
			&SimdCrack::InitAndRun,
			&simdcrack
		)
	);

	return 0;
}
