#pragma once
#include <cstddef>
#include <span>
#include <string>
namespace cloudy {
// Fills contents from a regular file that only the current user controls and
// whose size matches exactly. Returns false when the file breaks those rules.
bool read_private_file(const std::string &path, std::span<std::byte> contents);
// Creates a file restricted to the current user. Never replaces an existing file.
void create_private_file(const std::string &path, std::span<const std::byte> contents);
} // namespace cloudy
