#include "./section.h"
#include "./chunk_format_versions/section_format.hpp"
#include <algorithm>
#include <compat.hpp>
#include <functional>

namespace mcmap {
namespace versions {
std::map<int, std::function<void(Section *, const nbt::NBT &)>> init = {
    {2840, init_versions::v2840}, {2534, init_versions::v2534},
    {1628, init_versions::v1628}, {0, init_versions::catchall},
};

std::map<int, std::function<void(Section *, const nbt::NBT &,
                                 const Section::biome_filter &)>>
    biomes = {
    {5131, biomes_versions::v5131},
    {2836, biomes_versions::v2836},
    {0, biomes_versions::catchall},
};
} // namespace versions
} // namespace mcmap

const Colors::Block _void;

Section::Section() : colors{&_void} {
  // The `colors` array needs to contain at least a color to have a defined behavious when uninitialized. `color_at` is called 4096x per section, it is critical for it to avoid if-elses.

  // This is set to the maximum index available as not to trigger a beacon detection by error
  beaconIndex = std::numeric_limits<block_array::value_type>::max();

  // Make sure all the blocks are air - thanks to the default value in `colors`
  blocks.fill(std::numeric_limits<block_array::value_type>::min());
  lights.fill(std::numeric_limits<light_array::value_type>::min());
  biomes.fill(0);
}

void Section::loadPalette(const Colors::Palette &defined,
                          Diagnostics::Report *report) {
  // Pick the colors from the Palette
  for (const auto &color : palette) {
    const string namespacedId = color.id;
    auto query = defined.find(namespacedId);

    if (query == defined.end()) {
      logger::debug("Color of block {} not found", namespacedId);
      if (report)
        report->missing_color(namespacedId);
      colors.push_back(&_void);
    } else {
      colors.push_back(&query->second);
      if (namespacedId == "minecraft:beacon")
        beaconIndex = colors.size() - 1;
    }
  }
}

Section::Section(const nbt::NBT &raw_section, const int dataVersion,
                 const Coordinates chunk)
    : Section() {

  // Get data from the NBT
  Y = raw_section["Y"].get<int8_t>();
  this->parent_chunk_coordinates = chunk;

  auto init_it = compatible(mcmap::versions::init, dataVersion);

  if (init_it != mcmap::versions::init.end()) {
    init_it->second(this, raw_section);
  }

  readBiomes(raw_section, dataVersion,
             [](const std::vector<std::string> &) { return true; });

  // Iron out potential corruption errors
  for (block_array::reference index : blocks) {
    if (index > palette.size() - 1) {
      logger::trace("Malformed section: block is undefined in palette");
      index = 0;
    }
  }

  // Import lighting data if present
  if (raw_section.contains("BlockLight")) {
    const nbt::NBT::tag_byte_array_t *blockLights =
        raw_section["BlockLight"].get<const nbt::NBT::tag_byte_array_t *>();

    if (blockLights->size() == 2048) {
      for (nbt::NBT::tag_byte_array_t::size_type i = 0; i < blockLights->size();
           i++) {
        lights[i] = blockLights->at(i);
      }
    }
  }
}

Section::Section(const nbt::NBT &raw_section, const int dataVersion,
                 const biome_filter &decode)
    : Section() {
  Y = raw_section["Y"].get<int8_t>();
  readBiomes(raw_section, dataVersion, decode);
}

void Section::readBiomes(const nbt::NBT &raw_section, const int dataVersion,
                         const biome_filter &decode) {
  auto biomes_it = compatible(mcmap::versions::biomes, dataVersion);

  if (biomes_it != mcmap::versions::biomes.end())
    biomes_it->second(this, raw_section, decode);

  // Iron out potential corruption errors
  for (biome_array::reference index : biomes) {
    if (index >= biome_palette.size()) {
      logger::trace("Malformed section: biome is undefined in palette");
      index = 0;
    }
  }
}

namespace {
// Pack palette indexes of `bits` bits into longs. Before 1.16, indexes are packed back to back and can span two longs; since then, longs are padded with 0s when an index cannot fit.
template <typename Indexes>
std::vector<uint64_t> pack(const Indexes &indexes, const uint8_t bits,
                           const bool spanning) {
  std::vector<uint64_t> states;

  if (spanning) {
    states.resize((indexes.size() * bits + 63) / 64, 0);

    for (size_t i = 0; i < indexes.size(); i++) {
      const size_t bit = i * bits;
      const uint8_t padding = bit & 63;
      const uint64_t value = indexes[i];

      states[bit >> 6] |= value << padding;

      // Write the overflowing bits at the start of the next long
      if (padding + bits > 64)
        states[(bit >> 6) + 1] |= value >> (64 - padding);
    }
  } else {
    const size_t blocksPerLong = 64 / bits;
    states.resize((indexes.size() + blocksPerLong - 1) / blocksPerLong, 0);

    for (size_t i = 0; i < indexes.size(); i++)
      states[i / blocksPerLong] |= uint64_t(indexes[i])
                                   << ((i % blocksPerLong) * bits);
  }

  return states;
}

// Write palette entries in the layout of `dataVersion`. Since 26.3-snapshot-7, the entries are bare string ids only if none of them needs a compound. Returns false if the entries are not all of the same type, which the list holding them requires: unrecognized entries are written back as they were read, whatever their type.
bool serialize(const std::vector<BlockState> &palette, const int dataVersion,
               std::vector<nbt::NBT> &entries) {
  const bool bare =
      std::all_of(palette.begin(), palette.end(),
                  [](const BlockState &state) { return state.can_be_bare(); });

  entries.clear();
  entries.reserve(palette.size());

  for (const auto &state : palette)
    entries.push_back(dataVersion >= 5009 ? state.to_nbt_post5009(bare)
                                          : state.to_nbt_pre5009());

  return std::all_of(entries.begin(), entries.end(),
                     [&entries](const nbt::NBT &entry) {
                       return entry.get_type() == entries.front().get_type();
                     });
}

// Drop the palette entries no index uses, keeping the order of the others, and point the indexes to the entries left. Returns false if an index is outside the palette.
template <typename Entry, typename Indexes>
bool compact(const std::vector<Entry> &palette, Indexes &indexes,
             std::vector<Entry> &compacted) {
  std::vector<bool> used(palette.size(), false);

  for (const auto index : indexes) {
    if (index >= palette.size())
      return false;

    used[index] = true;
  }

  std::vector<size_t> remap(palette.size());
  compacted.clear();

  for (size_t i = 0; i < palette.size(); i++) {
    if (used[i]) {
      remap[i] = compacted.size();
      compacted.push_back(palette[i]);
    }
  }

  for (auto &index : indexes)
    index = remap[index];

  return true;
}

// Biome indexes in the layout of `dataVersion`: per block since 26.4, per cell of 4x4x4 blocks indexed x + 4z + 16y before. Returns false if the blocks of a cell do not share their biome, which the older layout cannot hold.
bool biome_layout(const Section::biome_array &biomes, const int dataVersion,
                  std::vector<uint8_t> &indexes) {
  if (dataVersion >= 5131) {
    indexes.assign(biomes.begin(), biomes.end());
    return true;
  }

  indexes.assign(64, 0);

  for (size_t index = 0; index < biomes.size(); index++) {
    const size_t x = index & 0xf, z = (index >> 4) & 0xf, y = index >> 8;
    const size_t cell = (x >> 2) + 4 * (z >> 2) + 16 * (y >> 2);

    // The corner of a cell comes first among its blocks, and sets the biome the others must have
    if (!(x & 3) && !(z & 3) && !(y & 3))
      indexes[cell] = biomes[index];
    else if (indexes[cell] != biomes[index])
      return false;
  }

  return true;
}
} // namespace

bool Section::to_nbt(nbt::NBT &section, const int dataVersion) const {
  if (dataVersion < 1628) {
    logger::error("Writing sections of DataVersion {} is not supported",
                  dataVersion);
    return false;
  }

  // Since 1.18, the biomes are stored in the sections too
  const bool with_biomes = dataVersion >= 2836 && !biome_palette.empty();
  std::vector<uint8_t> biome_indexes;
  std::vector<std::string> biome_entries;

  if (with_biomes) {
    if (!biome_layout(biomes, dataVersion, biome_indexes)) {
      logger::error("Section {}: biomes vary inside cells of 4x4x4 blocks, "
                    "which DataVersion {} cannot hold",
                    Y, dataVersion);
      return false;
    }

    if (!compact(biome_palette, biome_indexes, biome_entries)) {
      logger::error("Section {}: biome is undefined in palette", Y);
      return false;
    }
  }

  block_array indexes = blocks;
  std::vector<BlockState> compacted;
  std::vector<nbt::NBT> entries;

  if (!palette.empty()) {
    if (!compact(palette, indexes, compacted)) {
      logger::error("Section {}: block is undefined in palette", Y);
      return false;
    }

    if (!serialize(compacted, dataVersion, entries)) {
      logger::error("Section {}: palette entries of different types cannot "
                    "be written to a list",
                    Y);
      return false;
    }
  }

  // Nothing is written before both are converted, so that a section that cannot be is left as it was
  if (with_biomes) {
    if (!section.contains("biomes") || !section["biomes"].is_compound())
      section["biomes"] = nbt::NBT(nbt::NBT::tag_compound_t(), "biomes");

    std::vector<nbt::NBT> names;
    for (const auto &name : biome_entries)
      names.push_back(nbt::NBT(name));

    nbt::NBT &biome_states = section["biomes"];
    biome_states["palette"] = nbt::NBT(names, "palette");

    // The length in bits of a biome is the log2 of the palette's size, with no minimum: a section with a single biome has no data array
    uint8_t bits = 0;
    while ((size_t(1) << bits) < biome_entries.size())
      bits++;

    if (!bits)
      biome_states.erase("data");
    else
      biome_states["data"] =
          nbt::NBT(pack(biome_indexes, bits, false), "data");
  }

  if (palette.empty())
    return true;

  // The length in bits of a block is the log2 of the palette's size or 4, whichever is greatest
  uint8_t bits = 4;
  while ((size_t(1) << bits) < compacted.size())
    bits++;

  if (dataVersion < 2840) {
    section["Palette"] = nbt::NBT(entries, "Palette");
    section["BlockStates"] =
        nbt::NBT(pack(indexes, bits, dataVersion < 2534), "BlockStates");
    return true;
  }

  if (!section.contains("block_states") ||
      !section["block_states"].is_compound())
    section["block_states"] =
        nbt::NBT(nbt::NBT::tag_compound_t(), "block_states");

  nbt::NBT &block_states = section["block_states"];
  block_states["palette"] = nbt::NBT(entries, "palette");

  // Since 1.18, a section filled with a single block has no data array
  if (compacted.size() == 1)
    block_states.erase("data");
  else
    block_states["data"] = nbt::NBT(pack(indexes, bits, false), "data");

  return true;
}
