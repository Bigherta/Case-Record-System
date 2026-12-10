#pragma once
#include <iosfwd>

namespace archive
{
class Archive;
void run_cli(Archive &db, std::istream &input, std::ostream &output);
} // namespace archive
