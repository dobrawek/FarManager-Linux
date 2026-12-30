#include "platform.fs.hpp"

#include <clocale>
#include <iostream>

int main(int argc, char** argv)
{
	if (argc != 3 || !std::setlocale(LC_CTYPE, "C.UTF-8"))
	{
		std::cerr << "Usage: far-mask MASK DIRECTORY (requires C.UTF-8)\n";
		return 2;
	}

	const auto Mask = os::fs::decode(argv[1]);
	const auto Directory = os::fs::decode(argv[2]);
	if (!Mask || Mask->contains(L'/') || !Directory || Directory->empty())
		return 2;

	try
	{
		const os::fs::enum_files Files(*Directory + L"/" + *Mask);
		for (const auto& Entry: Files)
			std::cout << os::fs::native_path(Entry.FileName).native() << '\n';
		if (Files.skipped())
			std::cerr << "Skipped entries: " << Files.skipped() << '\n';
	}
	catch (const std::filesystem::filesystem_error& Error)
	{
		std::cerr << Error.what() << '\n';
		return 1;
	}
}
