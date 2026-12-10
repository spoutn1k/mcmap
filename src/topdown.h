#pragma once

#include "./chunk.h"
#include <filesystem>
#include <map.hpp>
#include <optional>
#include <progress.hpp>
#include <set>
#include <vector>

// The cell of 4x4 blocks a block is in, the horizontal size of the cells biomes were stored in before 26.4
#define CELL(x) ((x) >> 2)

namespace mcmap {

// A flat map of terrain seen from above, with north on top. It is meant to locate terrain and pick coordinates: each cell of 4x4 block columns holds the biome at the top of its north-west column, or the first of the biomes looked for met going down that column.
struct TopDownMap {
  // The blocks drawn; the map's top left cell is the cell of minX minZ
  World::Coordinates map;
  // The biomes looked for below the top, none to only draw the biomes at the top
  std::set<std::string> wanted;
  // The biome of each cell row by row, as its index in biomes plus one; 0 for the cells left empty
  std::vector<uint16_t> cells;
  // The Y of the block of each cell's biome
  std::vector<int16_t> heights;
  // The biomes met at any height in the chunks drawn, in the order they were met
  std::vector<std::string> biomes;
  // The structures starting in the chunks read, in the order they were met; their pieces can reach out of the map
  std::vector<Structure> structures;

  TopDownMap() = default;
  // An empty map of the blocks of an area, looking for some biomes below the top
  explicit TopDownMap(const World::Coordinates &,
                      const std::set<std::string> &wanted = {});

  size_t width() const {
    return map.isUndefined() ? 0 : CELL(map.maxX) - CELL(map.minX) + 1;
  }

  size_t height() const {
    return map.isUndefined() ? 0 : CELL(map.maxZ) - CELL(map.minZ) + 1;
  }

  // The index of the cell holding the block x z, counting cells row by row
  inline size_t cell(int32_t x, int32_t z) const {
    return (CELL(z) - CELL(map.minZ)) * width() + (CELL(x) - CELL(map.minX));
  }

  // The biome of the cell holding the block x z, empty out of the map and for the cells left empty
  std::string biome(int32_t x, int32_t z) const;
  // The Y the biome of the cell holding the block x z was found at, when it is one of the biomes looked for
  std::optional<int16_t> found(int32_t x, int32_t z) const;

  // Draw the cells of a chunk from its sections holding biomes, from the top down, with the biomes decoded for the topmost one and the ones holding biomes looked for
  void draw(const Chunk::coordinates &, const Chunk::section_array_t &);
  // Draw the chunks of a region file within the map and gather the structures starting in them; chunks not fully generated or older than 1.18 are left transparent, but their structures are gathered as they are planned before the terrain is generated
  void draw_region(const fs::path &regionDir, const Chunk::coordinates &);
};

// The color of a biome on maps; biomes missing from the known ones, as the ones of datapacks, get a color made from their name
Colors::Color biomeColor(const std::string &);

// The hue of a structure on maps in degrees, made from its id for each kind of structure to get one of its own
int structureHue(const std::string &);

// Draw the chunks of a region folder within the given coordinates as a map per region file, covering the region's part of the coordinates and looking for some biomes below the top; each map is handed to the callback as soon as it is drawn, one at a time, and before the progress counts its region. The regions left are skipped once the callback returns false
void topdown_regions(const fs::path &regionDir, const World::Coordinates &,
                     const std::set<std::string> &wanted,
                     const std::function<bool(TopDownMap &&)> &,
                     Progress::Callback = Progress::Status::quiet);

} // namespace mcmap
