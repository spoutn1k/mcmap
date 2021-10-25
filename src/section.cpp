#include "./section.h"
#include "./chunk_format_versions/section_format.hpp"
#include <compat.hpp>
#include <functional>

namespace mcmap {
namespace versions {
std::map<int, std::function<void(Section *, const nbt::NBT &)>> init = {
    {5009, init_versions::v5009}, {3100, init_versions::v3100},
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
    const string namespacedId = color["Name"].get<string>();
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

void Section::to_nbt(nbt::NBT &section) {
  std::vector<uint64_t> blockstates;

  if (!palette.size())
    return;

  section["Palette"] = nbt::NBT(this->palette, "Palette");

  const uint8_t blockBitLength =
      std::max(uint8_t(ceil(log2(this->palette.size()))), uint8_t(4));

  const std::vector<uint64_t>::size_type blocksPerLong =
      sizeof(uint64_t) * 8 / blockBitLength;

  const std::vector<uint64_t>::size_type states =
      ceil(float(this->blocks.size()) / blocksPerLong);

  blockstates.resize(states);

  auto block_i = this->blocks.begin();

  for (std::vector<uint64_t>::size_type index = 0; index < states; index++) {
    uint64_t blockstate = 0;

    for (std::vector<uint64_t>::size_type b = 0; b < blocksPerLong; b++) {
      blockstate = blockstate | (uint64_t(*block_i++) << (blockBitLength * b));
    }

    blockstates[index] = blockstate;
  }

  section["BlockStates"] = nbt::NBT(blockstates, "BlockStates");
}
