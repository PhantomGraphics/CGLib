#pragma once

#include "PLYFile.h"
#include <functional>
#include <iosfwd>
#include <optional>

namespace Phantom::File {

enum class PlyEncoding { Ascii, LittleEndian, BigEndian };

struct PlyField {
    std::string name;
    PLYType type;
    std::optional<PLYType> countType;
};

struct PlyElement {
    std::string name;
    size_t count;
    std::vector<PlyField> fields;
};

struct PlyHeader {
    PlyEncoding encoding = PlyEncoding::Ascii;
    std::vector<PlyElement> elements;
};

struct PlyRow {
    // Both arrays use header property indices. Lists is empty for scalar-only elements.
    std::vector<double> scalars;
    std::vector<std::vector<double>> lists;
};

using PlyRowSink = std::function<bool(const PlyRow&)>;

bool readPlyHeader(std::istream& stream, PlyHeader& header);

// Read the next element in header order. Without a sink, consume its data.
bool readPlyRows(std::istream& stream, PlyEncoding encoding, const PlyElement& element,
    const PlyRowSink& sink = {});

}
