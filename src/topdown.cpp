#include "./topdown.h"
#include "./worldloader.h"
#include <atomic>
#ifdef _OPENMP
#include <omp.h>
#endif

namespace mcmap {

// Colors of the known biomes, in the spirit of the usual biome viewers: blue oceans, green forests, white snow
const std::map<std::string, Colors::Color> biomeColors = {
    {"minecraft:badlands", "#d94515"},
    {"minecraft:bamboo_jungle", "#768e14"},
    {"minecraft:basalt_deltas", "#403636"},
    {"minecraft:beach", "#fade55"},
    {"minecraft:birch_forest", "#307444"},
    {"minecraft:cherry_grove", "#f4b6d2"},
    {"minecraft:cold_ocean", "#202070"},
    {"minecraft:crimson_forest", "#dd0808"},
    {"minecraft:dappled_forest", "#4c7a34"},
    {"minecraft:dark_forest", "#40511a"},
    {"minecraft:deep_cold_ocean", "#202038"},
    {"minecraft:deep_dark", "#0e2b33"},
    {"minecraft:deep_frozen_ocean", "#404090"},
    {"minecraft:deep_lukewarm_ocean", "#000040"},
    {"minecraft:deep_ocean", "#000030"},
    {"minecraft:desert", "#fa9418"},
    {"minecraft:dripstone_caves", "#866043"},
    {"minecraft:end_barrens", "#a8aa6a"},
    {"minecraft:end_highlands", "#d7d98c"},
    {"minecraft:end_midlands", "#c2c47b"},
    {"minecraft:eroded_badlands", "#ff6d3d"},
    {"minecraft:flower_forest", "#2d8e49"},
    {"minecraft:forest", "#056621"},
    {"minecraft:frozen_ocean", "#7070d6"},
    {"minecraft:frozen_peaks", "#b0d0f0"},
    {"minecraft:frozen_river", "#a0a0ff"},
    {"minecraft:grove", "#6e8f75"},
    {"minecraft:ice_caves", "#8fc8e0"},
    {"minecraft:ice_spikes", "#b4dcdc"},
    {"minecraft:jagged_peaks", "#dcdcdc"},
    {"minecraft:jungle", "#537b09"},
    {"minecraft:lukewarm_ocean", "#000090"},
    {"minecraft:lush_caves", "#4f8a1f"},
    {"minecraft:mangrove_swamp", "#2c6e4a"},
    {"minecraft:meadow", "#8fc96d"},
    {"minecraft:mushroom_fields", "#ff00ff"},
    {"minecraft:nether_wastes", "#bf3b3b"},
    {"minecraft:ocean", "#000070"},
    {"minecraft:old_growth_birch_forest", "#589c6c"},
    {"minecraft:old_growth_pine_taiga", "#596651"},
    {"minecraft:old_growth_spruce_taiga", "#818e79"},
    {"minecraft:pale_garden", "#a5aaa2"},
    {"minecraft:plains", "#8db360"},
    {"minecraft:river", "#0000ff"},
    {"minecraft:savanna", "#bdb25f"},
    {"minecraft:savanna_plateau", "#a79d64"},
    {"minecraft:small_end_islands", "#4b4bab"},
    {"minecraft:snowy_beach", "#faf0c0"},
    {"minecraft:snowy_plains", "#ffffff"},
    {"minecraft:snowy_slopes", "#e0e8f0"},
    {"minecraft:snowy_taiga", "#31554a"},
    {"minecraft:soul_sand_valley", "#5e3830"},
    {"minecraft:sparse_jungle", "#628b17"},
    {"minecraft:stony_peaks", "#8a8a80"},
    {"minecraft:stony_shore", "#a2a284"},
    {"minecraft:sulfur_caves", "#c8b432"},
    {"minecraft:sunflower_plains", "#b5db88"},
    {"minecraft:swamp", "#07f9b2"},
    {"minecraft:taiga", "#0b6659"},
    {"minecraft:the_end", "#8080ff"},
    {"minecraft:the_void", "#000000"},
    {"minecraft:warm_ocean", "#0000ac"},
    {"minecraft:warped_forest", "#49907b"},
    {"minecraft:windswept_forest", "#507050"},
    {"minecraft:windswept_gravelly_hills", "#888888"},
    {"minecraft:windswept_hills", "#606060"},
    {"minecraft:windswept_savanna", "#e5da87"},
    {"minecraft:wooded_badlands", "#b09765"},
};

Colors::Color biomeColor(const std::string &biome) {
  auto query = biomeColors.find(biome);

  if (query != biomeColors.end())
    return query->second;

  // Unknown biomes get colors of their own, for each to stand out
  const size_t hash = std::hash<std::string>()(biome);

  Colors::Color color;
  color.R = hash;
  color.G = hash >> 8;
  color.B = hash >> 16;
  color.ALPHA = 255;

  return color;
}

int structureHue(const std::string &structure) {
  return std::hash<std::string>()(structure) % 360;
}

TopDownMap::TopDownMap(const World::Coordinates &area,
                       const std::set<std::string> &wanted)
    : map(area), wanted(wanted) {
  cells.resize(width() * height(), 0);
  heights.resize(width() * height(), 0);
}

std::string TopDownMap::biome(int32_t x, int32_t z) const {
  if (cells.empty() || CELL(x) < CELL(map.minX) || CELL(x) > CELL(map.maxX) ||
      CELL(z) < CELL(map.minZ) || CELL(z) > CELL(map.maxZ))
    return std::string();

  const uint16_t index = cells[cell(x, z)];

  return index ? biomes[index - 1] : std::string();
}

std::optional<int16_t> TopDownMap::found(int32_t x, int32_t z) const {
  if (!wanted.count(biome(x, z)))
    return std::nullopt;

  return heights[cell(x, z)];
}

void TopDownMap::draw(const Chunk::coordinates &position,
                      const Chunk::section_array_t &sections) {
  if (sections.empty())
    return;

  // Biomes are indexes in the palette of each section, so find them in the map's once
  std::vector<std::vector<uint16_t>> indexes;

  // Chunks are drawn by several threads at once, sharing the biomes of the map
#ifdef _OPENMP
#pragma omp critical(topdown_biomes)
#endif
  {
    for (const Section &section : sections) {
      std::vector<uint16_t> &mapped = indexes.emplace_back();

      for (const auto &biome : section.biome_palette) {
        auto known = std::find(biomes.begin(), biomes.end(), biome);

        if (known == biomes.end())
          known = biomes.insert(biomes.end(), biome);

        mapped.push_back(known - biomes.begin() + 1);
      }
    }
  }

  // The sections holding biomes looked for, with whether each biome of their palette is one
  std::vector<std::pair<size_t, std::vector<bool>>> searched;

  for (size_t i = 0; i < sections.size(); i++) {
    std::vector<bool> looked;

    for (const auto &biome : sections[i].biome_palette)
      looked.push_back(wanted.count(biome));

    if (std::find(looked.begin(), looked.end(), true) != looked.end())
      searched.emplace_back(i, std::move(looked));
  }

  const Section &top = sections.front();

  for (uint8_t x = 0; x < CHUNKSIZE; x += 4)
    for (uint8_t z = 0; z < CHUNKSIZE; z += 4) {
      const int32_t blockX = (position.x << 4) + x,
                    blockZ = (position.z << 4) + z;

      if (CELL(blockX) < CELL(map.minX) || CELL(blockX) > CELL(map.maxX) ||
          CELL(blockZ) < CELL(map.minZ) || CELL(blockZ) > CELL(map.maxZ))
        continue;

      const size_t at = cell(blockX, blockZ);

      // The biome at the top, unless one of the biomes looked for is met going down
      cells[at] = indexes.front()[top.biome_at(x, 15, z)];
      heights[at] = top.Y * 16 + 15;

      [&] {
        for (const auto &[i, looked] : searched)
          for (int8_t y = 15; y >= 0; y--) {
            const uint8_t biome = sections[i].biome_at(x, y, z);

            if (looked[biome]) {
              cells[at] = indexes[i][biome];
              heights[at] = sections[i].Y * 16 + y;
              return;
            }
          }
      }();
    }
}

// Leave out the pieces of a structure lying within another one seen from above, as they add nothing to its outline on maps; pieces are checked from the largest down, for the ones holding others to be kept first and only one of the pieces over the same columns to be kept
static void prune_pieces(Structure &structure) {
  auto area = [](const BoundingBox &box) {
    return int64_t(box.maxX - box.minX + 1) * (box.maxZ - box.minZ + 1);
  };

  std::stable_sort(
      structure.pieces.begin(), structure.pieces.end(),
      [&](const BoundingBox &a, const BoundingBox &b) {
        return area(a) > area(b);
      });

  std::vector<BoundingBox> kept;

  for (const BoundingBox &piece : structure.pieces)
    if (std::none_of(kept.begin(), kept.end(), [&](const BoundingBox &other) {
          return other.contains_columns(piece);
        }))
      kept.push_back(piece);

  structure.pieces = std::move(kept);
}

void TopDownMap::draw_region(const fs::path &regionDir,
                             const Chunk::coordinates &region) {
  // Chunks are only read for their biomes, block colors are not needed
  const Colors::Palette none;
  Terrain::Data world(regionDir, none);

  // The chunks of the region within the map
  const int32_t minX = std::max(region.x << 5, CHUNK(map.minX)),
                maxX = std::min((region.x << 5) + 31, CHUNK(map.maxX)),
                minZ = std::max(region.z << 5, CHUNK(map.minZ)),
                maxZ = std::min((region.z << 5) + 31, CHUNK(map.maxZ));

  // The structures of the region, gathered apart from the threads drawing other regions of the map
  std::vector<Structure> found;

  // The biomes of the topmost section are decoded for the biomes at the top, and the ones of the sections below only for the biomes looked for
  Chunk::section_array_t sections;
  bool top;

  const Section::biome_filter decode =
      [&](const std::vector<std::string> &palette) {
        return std::exchange(top, false) ||
               std::any_of(palette.begin(), palette.end(),
                           [&](const std::string &biome) {
                             return wanted.count(biome);
                           });
      };

  for (int32_t x = minX; x <= maxX; x++)
    for (int32_t z = minZ; z <= maxZ; z++) {
      nbt::NBT data;

      if (!world.readChunk({x, z}, data))
        continue;

      // Structures are planned before the terrain is generated, so the ones of chunks still being generated are gathered too
      std::vector<Chunk::coordinates> references;
      Chunk::read_structures(data, found, references);

      top = true;

      // Chunks still being generated are left out, as in renders
      if (Chunk::assert_chunk(data) == Chunk::FULL &&
          Chunk::read_biomes(data, sections, decode))
        draw({x, z}, sections);
    }

  for (Structure &structure : found)
    prune_pieces(structure);

#ifdef _OPENMP
#pragma omp critical(topdown_structures)
#endif
  {
    structures.insert(structures.end(), found.begin(), found.end());
  }
}

// The region files of a region folder holding chunks within the coordinates
static std::vector<Chunk::coordinates>
region_files(const fs::path &regionDir, const World::Coordinates &area) {
  std::vector<Chunk::coordinates> regions;

  for (int32_t x = REGION(CHUNK(area.minX)); x <= REGION(CHUNK(area.maxX)); x++)
    for (int32_t z = REGION(CHUNK(area.minZ)); z <= REGION(CHUNK(area.maxZ));
         z++)
      if (fs::exists(regionDir / fmt::format("r.{}.{}.mca", x, z)))
        regions.push_back({x, z});

  return regions;
}

void topdown_regions(const fs::path &regionDir, const World::Coordinates &area,
                     const std::set<std::string> &wanted,
                     const std::function<bool(TopDownMap &&)> &drawn,
                     Progress::Callback cb) {
  const std::vector<Chunk::coordinates> regions = region_files(regionDir, area);

  Progress::Status s = Progress::Status(regions.size(), cb, Progress::RENDERING);

  // Set once the callback turns down the maps, for the threads to skip the regions left as loops in parallel cannot be broken out of
  std::atomic<bool> stopped(false);

#ifdef _OPENMP
#pragma omp parallel for schedule(dynamic)
#endif
  for (OMP_FOR_INDEX i = 0; i < regions.size(); i++) {
    if (stopped)
      continue;

    // The blocks of the region within the area
    TopDownMap image(World::Coordinates(
                         std::max(regions[i].x << 9, area.minX), 0,
                         std::max(regions[i].z << 9, area.minZ),
                         std::min((regions[i].x << 9) + 511, area.maxX), 0,
                         std::min((regions[i].z << 9) + 511, area.maxZ)),
                     wanted);

    image.draw_region(regionDir, regions[i]);

#ifdef _OPENMP
#pragma omp critical
#endif
    {
      if (!stopped) {
        stopped = !drawn(std::move(image));
        s.increment();
      }
    }
  }
}

} // namespace mcmap
