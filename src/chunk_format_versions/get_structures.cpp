#include "get_structures.hpp"

namespace mcmap {
namespace versions {
namespace structures_versions {
namespace {
// Starts are keyed by the id of their structure, which 26.4 no longer repeats in the start itself; starts without pieces, as the ones with the id INVALID before 1.18, hold no structure
void read_starts(const nbt::NBT &starts, std::vector<Structure> &structures) {
  for (auto it = starts.begin(); it != starts.end(); ++it) {
    Structure structure{it.key(), structure::pieces(*it)};

    if (!structure.pieces.empty())
      structures.push_back(std::move(structure));
  }
}

void read_references(const nbt::NBT &references,
                     std::vector<Coordinates> &positions) {
  for (const auto &list : references) {
    const auto *packed = list.get<const nbt::NBT::tag_long_array_t *>();
    if (!packed)
      continue;

    for (const int64_t position : *packed)
      positions.push_back(structure::unpack(position));
  }
}

void read(const nbt::NBT &structures, const std::string &starts_key,
          std::vector<Structure> &starts,
          std::vector<Coordinates> &references) {
  if (structures.contains(std::string(starts_key)))
    read_starts(structures[starts_key], starts);

  if (structures.contains("References"))
    read_references(structures["References"], references);
}
} // namespace

void v2844(const nbt::NBT &chunk, std::vector<Structure> &starts,
           std::vector<Coordinates> &references) {
  if (chunk.contains("structures"))
    read(chunk["structures"], "starts", starts, references);
}

void v1628(const nbt::NBT &chunk, std::vector<Structure> &starts,
           std::vector<Coordinates> &references) {
  if (chunk.contains("Level") && chunk["Level"].contains("Structures"))
    read(chunk["Level"]["Structures"], "Starts", starts, references);
}

void catchall(const nbt::NBT &chunk, std::vector<Structure> &,
              std::vector<Coordinates> &) {
  logger::trace("Unsupported DataVersion: {}", chunk["DataVersion"].get<int>());
}
} // namespace structures_versions
} // namespace versions
} // namespace mcmap
