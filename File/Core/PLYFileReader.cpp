#include "PLYFileReader.h"
#include "PlyStream.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>

namespace Phantom::File {

bool PLYFileReader::read(const std::filesystem::path& filename)
{
    std::ifstream stream(filename, std::ios::binary);
    return stream && read(stream);
}

bool PLYFileReader::read(std::istream& stream)
{
    PlyHeader header;
    if (!readPlyHeader(stream, header)) return false;

    PLYFile next;
    for (const auto& element : header.elements) {
        PlyRowSink sink;
        if (element.name == "vertex") {
            std::vector<size_t> indices;
            for (size_t i = 0; i < element.fields.size(); ++i) {
                if (element.fields[i].countType) continue;
                // The mesh representation exposes vertex attributes as floats.
                next.properties.emplace_back(element.fields[i].name, PLYType::FLOAT);
                indices.push_back(i);
            }
            sink = [&, indices = std::move(indices)](const PlyRow& row) {
                auto& values = next.vertices.emplace_back().values;
                values.reserve(indices.size());
                for (const auto i : indices) values.emplace_back(static_cast<float>(row.scalars[i]));
                return true;
            };
        } else if (element.name == "face" && element.count != 0) {
            auto field = std::find_if(element.fields.begin(), element.fields.end(), [](const PlyField& f) {
                return f.countType && (f.name == "vertex_indices" || f.name == "vertex_index");
            });
            if (field == element.fields.end()) {
                field = std::find_if(element.fields.begin(), element.fields.end(),
                    [](const PlyField& f) { return f.countType.has_value(); });
            }
            if (field == element.fields.end()) return false;
            const auto index = static_cast<size_t>(field - element.fields.begin());
            sink = [&, index](const PlyRow& row) {
                auto& face = next.faces.emplace_back();
                face.reserve(row.lists[index].size());
                for (const auto value : row.lists[index]) {
                    if (!std::isfinite(value) || value < 0 || value > std::numeric_limits<unsigned int>::max()
                        || std::trunc(value) != value) return false;
                    face.push_back(static_cast<unsigned int>(value));
                }
                return true;
            };
        }
        if (!readPlyRows(stream, header.encoding, element, sink)) return false;
    }
    ply = std::move(next);
    return true;
}

}
