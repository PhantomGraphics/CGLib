#pragma once

#include "OBJFile.h"
#include <filesystem>
#include <iosfwd>
#include <utility>

namespace Phantom {
	namespace File {

/// @brief Reads OBJ files.
class OBJFileReader
{
public:

	/// @brief Reads an OBJ file from disk.
	/// @param filePath Path to the OBJ file.
	/// @return True on success, false on failure.
	bool read(const std::filesystem::path& filePath);

	/// @brief Reads OBJ data from a stream.
	/// @param stream Input stream.
	/// @return True on success, false on failure.
	bool read(std::istream& stream);

	/// @brief Reads OBJ data and resolves material library paths relative to the supplied directory.
	bool read(std::istream& stream, const std::filesystem::path& directory);

	const std::vector<std::string>& warnings() const { return diagnostics; }

	/// @brief Returns the OBJ data read by the last read call.
	/// @return The parsed OBJFile object.
	OBJFile getOBJ() const & { return obj; }
	OBJFile getOBJ() && { return std::move(obj); }

private:
	bool read(std::istream& stream, const std::filesystem::path* directory);

	OBJFile obj;
	std::vector<std::string> diagnostics;
};

	}
}
