#include "../src/biome.h"
#include "./world.h"
#include <bitset>
#include <iostream>
#include <optional>
#include <unistd.h>


// Blocks of a chunk, as a mask per section indexed like the block states: x + 16z + 256y
using Blocks = std::map<int8_t, std::bitset<4096>>;

// The blocks of a chunk whose biome is one of the biomes, in the sections holding at least one
Blocks matching_blocks(nbt::NBT &chunk, const std::set<std::string> &biomes) {
  Blocks matching;
  nbt::NBT *sections = chunk_list(chunk, "sections", "Sections");
  const int version = chunk["DataVersion"].get<int>();

  if (!sections || version < SECTION_BIOMES)
    return matching;

  for (const auto &raw : *sections) {
    if (!raw.contains("Y") || !raw.contains("biomes") ||
        !raw["biomes"].contains("palette"))
      continue;

    // Only the sections listing one of the biomes are decoded
    bool listed = false;
    for (const auto &biome : raw["biomes"]["palette"])
      listed |= biomes.count(biome.get<std::string>()) > 0;

    if (!listed)
      continue;

    const Section section(raw, version);
    std::bitset<4096> blocks;

    for (size_t index = 0; index < blocks.size(); index++)
      blocks[index] =
          biomes.count(section.biome_palette[section.biomes[index]]) > 0;

    if (blocks.any())
      matching[section.Y] = blocks;
  }

  return matching;
}

// Index of a biome in a section's palette, added if missing
uint8_t biome_index(Section &section, const std::string &biome) {
  for (size_t i = 0; i < section.biome_palette.size(); i++)
    if (section.biome_palette[i] == biome)
      return i;

  section.biome_palette.push_back(biome);
  return section.biome_palette.size() - 1;
}

// Give the selected blocks of the target their biome in the source, in the format of the target
bool copy_biomes(nbt::NBT &from, nbt::NBT &to, const Blocks &selected) {
  const int source_version = from["DataVersion"].get<int>(),
            target_version = to["DataVersion"].get<int>();
  std::map<int8_t, const nbt::NBT *> source_sections;

  for (const auto &raw : *chunk_list(from, "sections", "Sections"))
    if (raw.contains("Y") && raw.contains("biomes"))
      source_sections[raw["Y"].get<int8_t>()] = &raw;

  for (auto &raw : *chunk_list(to, "sections", "Sections")) {
    if (!raw.contains("Y"))
      continue;

    const int8_t Y = raw["Y"].get<int8_t>();
    auto blocks = selected.find(Y);
    auto origin = source_sections.find(Y);

    if (blocks == selected.end() || origin == source_sections.end())
      continue;

    Section target(raw, target_version);
    const Section source(*origin->second, source_version);

    // A section without biomes takes the ones of the source for its other blocks
    if (target.biome_palette.empty()) {
      target.biome_palette = source.biome_palette;
      target.biomes = source.biomes;
    }

    for (size_t index = 0; index < blocks->second.size(); index++)
      if (blocks->second[index])
        target.biomes[index] =
            biome_index(target, source.biome_palette[source.biomes[index]]);

    if (!target.to_nbt(raw, target_version))
      return false;
  }

  return true;
}

// Whether a block is water or lava flowing, as opposed to a source block, whose level is 0
bool flowing(const BlockState &state) {
  return (state.id == "minecraft:water" || state.id == "minecraft:lava") &&
         state.property("level", "0") != "0";
}

// The selected blocks of a source chunk, without the water and lava flowing
Blocks without_flows(nbt::NBT &chunk, const Blocks &selected) {
  Blocks kept = selected;
  const int version = chunk["DataVersion"].get<int>();

  for (const auto &raw : *chunk_list(chunk, "sections", "Sections")) {
    if (!raw.contains("Y"))
      continue;

    auto blocks = kept.find(raw["Y"].get<int8_t>());
    if (blocks == kept.end())
      continue;

    const Section section(raw, version);
    if (section.palette.empty())
      continue;

    for (size_t index = 0; index < blocks->second.size(); index++)
      if (blocks->second[index] &&
          flowing(section.palette[section.blocks[index]]))
        blocks->second.reset(index);
  }

  return kept;
}

// Whether a block is part of the generated terrain, which the import replaces without asking: air, fluids, stone and the like, and ores
bool natural(const BlockState &state) {
  static const std::set<std::string> terrain = {
      "minecraft:air",        "minecraft:cave_air",
      "minecraft:void_air",   "minecraft:water",
      "minecraft:lava",       "minecraft:stone",
      "minecraft:deepslate",  "minecraft:granite",
      "minecraft:diorite",    "minecraft:andesite",
      "minecraft:tuff",       "minecraft:calcite",
      "minecraft:dirt",       "minecraft:gravel",
      "minecraft:sand",       "minecraft:red_sand",
      "minecraft:clay",       "minecraft:bedrock",
      "minecraft:netherrack", "minecraft:end_stone",
      "minecraft:blackstone", "minecraft:basalt",
      "minecraft:smooth_basalt", "minecraft:ancient_debris",
  };
  const std::string suffix = "_ore";

  return terrain.count(state.id) ||
         (state.id.size() > suffix.size() &&
          state.id.compare(state.id.size() - suffix.size(), suffix.size(),
                           suffix) == 0);
}

// The blocks to copy whose block in the target is not natural and differs from the one of the source, which the import would overwrite; counted per block id in `found`
Blocks conflicts(nbt::NBT &from, nbt::NBT &to, const Blocks &copied,
                 std::map<std::string, size_t> &found) {
  Blocks conflicting;
  const int source_version = from["DataVersion"].get<int>(),
            target_version = to["DataVersion"].get<int>();
  std::map<int8_t, const nbt::NBT *> source_sections;

  for (const auto &raw : *chunk_list(from, "sections", "Sections"))
    if (raw.contains("Y"))
      source_sections[raw["Y"].get<int8_t>()] = &raw;

  for (const auto &raw : *chunk_list(to, "sections", "Sections")) {
    if (!raw.contains("Y"))
      continue;

    const int8_t Y = raw["Y"].get<int8_t>();
    auto blocks = copied.find(Y);

    if (blocks == copied.end())
      continue;

    const Section target(raw, target_version);
    if (target.palette.empty())
      continue;

    auto origin = source_sections.find(Y);
    std::optional<Section> source;
    if (origin != source_sections.end())
      source.emplace(*origin->second, source_version);

    std::bitset<4096> mask;

    for (size_t index = 0; index < blocks->second.size(); index++) {
      if (!blocks->second[index])
        continue;

      const BlockState &state = target.palette[target.blocks[index]];

      if (natural(state) ||
          (source && !source->palette.empty() &&
           source->palette[source->blocks[index]] == state))
        continue;

      mask.set(index);
      found[state.id]++;
    }

    if (mask.any())
      conflicting[Y] = mask;
  }

  return conflicting;
}

// Ask on the terminal whether to overwrite the blocks; std::nullopt if no answer can be read
std::optional<bool> ask_overwrite() {
  if (!isatty(STDIN_FILENO))
    return std::nullopt;

  fmt::print(stderr, "Overwrite them with the blocks of the source? [y/N] ");
  std::string answer;

  if (!std::getline(std::cin, answer))
    return std::nullopt;

  return !answer.empty() && (answer[0] == 'y' || answer[0] == 'Y');
}

// The blocks of a chunk as a selection of world positions
Selection within(const ChunkCoordinates &pos, const Blocks &blocks) {
  return [pos, &blocks](int32_t x, int32_t y, int32_t z) {
    if ((x >> 4) != pos.x || (z >> 4) != pos.z)
      return false;

    const auto section = blocks.find(int8_t(y >> 4));
    return section != blocks.end() &&
           section->second[(x & 0x0f) + 16 * (z & 0x0f) + 256 * (y & 0x0f)];
  };
}

// Blocks of the biomes in each chunk of the source, read on demand; std::nullopt for the chunks missing or not fully generated
struct Index {
  Save &world;
  const std::set<std::string> &biomes;
  std::map<ChunkCoordinates, std::optional<Blocks>> cache;

  const std::optional<Blocks> &operator()(const ChunkCoordinates &pos) {
    auto query = cache.find(pos);

    if (query == cache.end()) {
      nbt::NBT chunk;
      std::optional<Blocks> matching;

      if (world.region(pos).get_chunk(pos, chunk) &&
          mcmap::Chunk::assert_chunk(chunk) == mcmap::Chunk::FULL)
        matching = matching_blocks(chunk, biomes);

      query = cache.emplace(pos, std::move(matching)).first;
    }

    return query->second;
  }
};

// Every block of the biomes in the source
void scan(const fs::path &directory, const std::set<std::string> &biomes,
          std::map<ChunkCoordinates, Blocks> &selected) {
  for (const auto &file : fs::directory_iterator(directory)) {
    const std::string name = file.path().filename().string();

    if (name.rfind("r.", 0) != 0 || file.path().extension() != ".mca")
      continue;

    const auto [rX, rZ] = Region::coordinates(file.path());
    Region region(file.path());

    for (int32_t z = 0; z < REGIONSIZE; z++) {
      for (int32_t x = 0; x < REGIONSIZE; x++) {
        const ChunkCoordinates pos = {(rX << 5) + x, (rZ << 5) + z};
        nbt::NBT chunk;

        if (!region.locations[Region::index(pos)].raw_data ||
            !region.get_chunk(pos, chunk) ||
            mcmap::Chunk::assert_chunk(chunk) != mcmap::Chunk::FULL)
          continue;

        Blocks blocks = matching_blocks(chunk, biomes);
        if (!blocks.empty())
          selected.emplace(pos, std::move(blocks));
      }
    }
  }
}

// The blocks of the biomes connected through their faces to the ones in the column of blocks at X Z, or to the block at X Y Z alone when Y is given; returns false if none of them is of the biomes
bool flood(Index &index, const int32_t X, const std::optional<int32_t> Y,
           const int32_t Z,
           std::map<ChunkCoordinates, Blocks> &selected) {
  std::vector<std::array<int32_t, 3>> pending;

  // Select a block of the biomes if it is not yet, and keep it to look at its neighbours
  const auto visit = [&](const int32_t x, const int32_t y, const int32_t z) {
    const ChunkCoordinates pos = {x >> 4, z >> 4};
    const auto &matching = index(pos);

    if (!matching)
      return;

    const auto section = matching->find(int8_t(y >> 4));
    const size_t block = (x & 0x0f) + 16 * (z & 0x0f) + 256 * (y & 0x0f);

    if (section == matching->end() || !section->second[block])
      return;

    auto &blocks = selected[pos][section->first];

    if (!blocks[block]) {
      blocks.set(block);
      pending.push_back({x, y, z});
    }
  };

  const auto &column = index({X >> 4, Z >> 4});

  if (!column)
    return false;

  if (Y)
    visit(X, *Y, Z);
  else
    for (const auto &[section, blocks] : *column)
      for (int32_t y = section << 4; y < (section << 4) + 16; y++)
        visit(X, y, Z);

  if (pending.empty())
    return false;

  while (!pending.empty()) {
    const auto [x, y, z] = pending.back();
    pending.pop_back();

    visit(x + 1, y, z);
    visit(x - 1, y, z);
    visit(x, y + 1, z);
    visit(x, y - 1, z);
    visit(x, y, z + 1);
    visit(x, y, z - 1);
  }

  return true;
}

// An area of blocks connected through their faces: its size, its extent, and the column of a block of it, to give to import it
struct Area {
  size_t blocks = 0;
  int32_t minX = INT32_MAX, minY = INT32_MAX, minZ = INT32_MAX,
          maxX = INT32_MIN, maxY = INT32_MIN, maxZ = INT32_MIN;
  int32_t X = 0, Y = 0, Z = 0;
};

// Split the blocks into the areas connected through their faces, the largest first
std::vector<Area> components(const std::map<ChunkCoordinates, Blocks> &all) {
  std::map<ChunkCoordinates, Blocks> seen;
  std::vector<Area> found;

  const auto selected = [&](const int32_t x, const int32_t y, const int32_t z) {
    const auto chunk = all.find({x >> 4, z >> 4});
    if (chunk == all.end())
      return false;
    const auto section = chunk->second.find(int8_t(y >> 4));
    return section != chunk->second.end() &&
           section->second[(x & 0x0f) + 16 * (z & 0x0f) + 256 * (y & 0x0f)];
  };

  // Mark a block as seen, returning whether it was not yet
  const auto mark = [&](const int32_t x, const int32_t y, const int32_t z) {
    auto &mask = seen[{x >> 4, z >> 4}][int8_t(y >> 4)];
    const size_t index = (x & 0x0f) + 16 * (z & 0x0f) + 256 * (y & 0x0f);
    if (mask[index])
      return false;
    mask.set(index);
    return true;
  };

  for (const auto &[pos, sections] : all)
    for (const auto &[Y, mask] : sections)
      for (size_t index = 0; index < mask.size(); index++) {
        const int32_t x = (pos.x << 4) + (index & 0x0f),
                      y = (Y << 4) + (index >> 8),
                      z = (pos.z << 4) + ((index >> 4) & 0x0f);

        if (!mask[index] || !mark(x, y, z))
          continue;

        Area area;
        area.X = x;
        area.Y = y;
        area.Z = z;
        std::vector<std::array<int32_t, 3>> pending = {{x, y, z}};

        while (!pending.empty()) {
          const auto [bx, by, bz] = pending.back();
          pending.pop_back();

          area.blocks++;
          area.minX = std::min(area.minX, bx);
          area.maxX = std::max(area.maxX, bx);
          area.minY = std::min(area.minY, by);
          area.maxY = std::max(area.maxY, by);
          area.minZ = std::min(area.minZ, bz);
          area.maxZ = std::max(area.maxZ, bz);

          const std::array<int32_t, 3> next[] = {
              {bx + 1, by, bz}, {bx - 1, by, bz}, {bx, by + 1, bz},
              {bx, by - 1, bz}, {bx, by, bz + 1}, {bx, by, bz - 1}};

          for (const auto &[nx, ny, nz] : next)
            if (selected(nx, ny, nz) && mark(nx, ny, nz))
              pending.push_back({nx, ny, nz});
        }

        found.push_back(area);
      }

  std::sort(found.begin(), found.end(), [](const Area &a, const Area &b) {
    return a.blocks > b.blocks;
  });

  return found;
}

// Whether one of the blocks is on the side of their chunk facing dx dz
bool on_side(const Blocks &blocks, const int32_t dx, const int32_t dz) {
  for (const auto &[Y, mask] : blocks)
    for (size_t index = 0; index < mask.size(); index++) {
      const int32_t x = index & 0x0f, z = (index >> 4) & 0x0f;

      if (mask[index] && ((dx > 0 && x == 15) || (dx < 0 && x == 0) ||
                          (dz > 0 && z == 15) || (dz < 0 && z == 0)))
        return true;
    }

  return false;
}

// The chunks missing from the source next to the selected blocks, past which the biomes may go on; the ones the target is missing too are left out, as they would not be copied and the target generates them itself
std::set<ChunkCoordinates>
ungenerated(Index &index, Save &destination,
            const std::map<ChunkCoordinates, Blocks> &selected) {
  const std::pair<int32_t, int32_t> sides[] = {
      {1, 0}, {-1, 0}, {0, 1}, {0, -1}};
  std::set<ChunkCoordinates> missing;

  for (const auto &[pos, blocks] : selected)
    for (const auto &[dx, dz] : sides) {
      const ChunkCoordinates next = {pos.x + dx, pos.z + dz};

      if (!index(next) && destination.chunk(next) && on_side(blocks, dx, dz))
        missing.insert(next);
    }

  return missing;
}

// The selected chunks of the target the game has yet to upgrade to hold the biomes of the source per block: saved before 26.4, or upgraded but left with more to generate than their biomes
std::set<ChunkCoordinates>
outdated(Save &source, Save &destination,
         const std::map<ChunkCoordinates, Blocks> &selected) {
  std::set<ChunkCoordinates> chunks;

  for (const auto &[pos, blocks] : selected) {
    if (nbt::NBT *to = destination.chunk(pos)) {
      if ((*to)["DataVersion"].get<int>() < BLOCK_BIOMES &&
          (*source.chunk(pos))["DataVersion"].get<int>() >= BLOCK_BIOMES)
        chunks.insert(pos);
      continue;
    }

    // The chunks being upgraded are not fully generated, and list the generation steps to run again; the ones to stop short of full are skipped like the other chunks not fully generated
    nbt::NBT chunk;
    if (destination.region(pos).get_chunk(pos, chunk) && chunk.is_compound() &&
        chunk.contains("retrogen") &&
        (!chunk["retrogen"].contains("target_status") ||
         chunk["retrogen"]["target_status"].get<std::string>() ==
             "minecraft:full"))
      chunks.insert(pos);
  }

  return chunks;
}

// Group the chunks touching each other, as their number and center, to give a position per area
std::vector<std::pair<size_t, ChunkCoordinates>>
areas(const std::set<ChunkCoordinates> &chunks) {
  std::set<ChunkCoordinates> left = chunks;
  std::vector<std::pair<size_t, ChunkCoordinates>> groups;

  while (!left.empty()) {
    std::vector<ChunkCoordinates> stack = {*left.begin()};
    size_t size = 0;
    int64_t sumX = 0, sumZ = 0;
    left.erase(left.begin());

    while (!stack.empty()) {
      const ChunkCoordinates pos = stack.back();
      stack.pop_back();
      size++;
      sumX += pos.x;
      sumZ += pos.z;

      for (int32_t dx = -1; dx <= 1; dx++)
        for (int32_t dz = -1; dz <= 1; dz++) {
          auto next = left.find({pos.x + dx, pos.z + dz});
          if (next != left.end()) {
            stack.push_back(*next);
            left.erase(next);
          }
        }
    }

    groups.push_back(
        {size, {int32_t(sumX / int64_t(size)), int32_t(sumZ / int64_t(size))}});
  }

  return groups;
}

void usage(const char *binary) {
  fmt::print(stderr,
             "Usage: {} [options] -biome NAME [-biome NAME ...] SOURCE TARGET "
             "[X [Y] Z]\n\n"
             "Copy the blocks of the SOURCE world whose biome is one of the "
             "biomes to the same\nposition in the TARGET world, which is "
             "modified in place: blocks, biomes, block\nentities and ticks. "
             "With a block position X Z, only copy the blocks of the\nbiomes "
             "connected through their faces to the ones in the column of "
             "blocks at X Z;\nwith X Y Z, only the ones connected to that "
             "block.\n"
             "Nothing is copied if the biomes border chunks the SOURCE has not "
             "generated\nbut the TARGET has, or cover chunks of the TARGET the "
             "game has yet to upgrade\nto hold them.\n\n"
             "  -biome NAME        biome to import, as minecraft:sulfur_caves; "
             "repeatable\n"
             "  -dim[ension] NAME  dimension to use; default is overworld\n"
             "  -entities          also copy the entities standing in the "
             "biomes, keeping the\n                     ones of the target; an "
             "entity the target holds is not\n                     added again\n"
             "  -keep              keep the blocks of the target that are not "
             "natural terrain,\n                     as opposed to stone, ores, "
             "air or water, instead of asking\n"
             "  -list              list the areas of the biomes in the "
             "SOURCE, connected\n                     through their faces, with "
             "a position X Y Z to import each;\n                     nothing is "
             "copied\n"
             "  -n                 dry run, do not write anything\n"
             "  -overwrite         overwrite the blocks of the target that are "
             "not natural\n                     terrain instead of asking\n"
             "  -relight           erase the light stored in and around the "
             "modified chunks,\n                     for the game to compute "
             "it again\n"
             "  -v[erbose]         toggle debug mode\n",
             binary);
}

int main(int argc, char **argv) {
  auto logger = spdlog::stderr_color_mt("biomeMover");
  spdlog::set_default_logger(logger);

  Dimension dim("overworld");
  std::set<std::string> biomes;
  bool dry_run = false, relight = false, entities = false, list = false;
  std::optional<bool> overwrite;
  std::vector<std::string> positional;

  for (int i = 1; i < argc; i++) {
    const std::string option = argv[i];

    if ((option == "-dim" || option == "-dimension") && i + 1 < argc)
      dim = Dimension(argv[++i]);
    else if (option == "-biome" && i + 1 < argc) {
      mcmap::biomes::warn_if_unknown(argv[++i]);
      biomes.insert(argv[i]);
    }
    else if (option == "-n")
      dry_run = true;
    else if (option == "-list")
      list = true;
    else if (option == "-entities")
      entities = true;
    else if (option == "-relight")
      relight = true;
    else if (option == "-overwrite")
      overwrite = true;
    else if (option == "-keep")
      overwrite = false;
    else if (option == "-v" || option == "-verbose")
      logger::set_level(spdlog::level::debug);
    else if (option == "-h" || option == "-help") {
      usage(argv[0]);
      return 0;
    } else
      positional.push_back(option);
  }

  const bool targeted = positional.size() == 4 || positional.size() == 5;
  bool numeric = true;
  for (size_t i = 2; i < positional.size(); i++)
    numeric &= isNumeric(positional[i].c_str());

  if ((positional.size() != 2 && !targeted) || biomes.empty() || !numeric) {
    usage(argv[0]);
    return 1;
  }

  SaveFile source_save(positional[0]), target_save(positional[1]);

  if (!source_save.valid() || !target_save.valid()) {
    logger::error("Source and target must be save folders");
    return 1;
  }

  const fs::path source_dir = source_save.region(dim),
                 target_dir = target_save.region(dim);

  if (source_dir.empty() || target_dir.empty()) {
    logger::error("Both worlds must contain the dimension {}", dim.to_string());
    return 1;
  }

  Save source(source_dir), destination(target_dir),
      source_entities(source_dir.parent_path() / "entities", false),
      destination_entities(target_dir.parent_path() / "entities", false);

  // Find the blocks without keeping the source chunks in memory: only the selected ones are loaded again below
  std::map<ChunkCoordinates, Blocks> selected;
  Index index{source, biomes, {}};

  if (list) {
    scan(source_dir, biomes, selected);
    const auto found = components(selected);

    logger::info("{} areas of the biomes in the source", found.size());
    for (const auto &area : found)
      fmt::print("{} {} {}\t{} blocks\tfrom {} {} {} to {} {} {}\n", area.X,
                 area.Y, area.Z, area.blocks, area.minX, area.minY, area.minZ,
                 area.maxX, area.maxY, area.maxZ);

    return 0;
  }

  if (targeted) {
    const int32_t X = atoi(positional[2].c_str()),
                  Z = atoi(positional.back().c_str());
    std::optional<int32_t> Y;
    if (positional.size() == 5)
      Y = atoi(positional[3].c_str());

    if (!flood(index, X, Y, Z, selected)) {
      logger::error("None of the biomes found in the source at {}{} {}", X,
                    Y ? fmt::format(" {}", *Y) : "", Z);
      return 1;
    }

    int32_t minX = INT32_MAX, minZ = INT32_MAX, maxX = INT32_MIN,
            maxZ = INT32_MIN, minY = INT32_MAX, maxY = INT32_MIN;
    for (const auto &[pos, sections] : selected)
      for (const auto &[Y, blocks] : sections)
        for (size_t index = 0; index < blocks.size(); index++) {
          if (!blocks[index])
            continue;

          const int32_t x = (pos.x << 4) + (index & 0x0f),
                        y = (Y << 4) + (index >> 8),
                        z = (pos.z << 4) + ((index >> 4) & 0x0f);
          minX = std::min(minX, x);
          maxX = std::max(maxX, x);
          minY = std::min(minY, y);
          maxY = std::max(maxY, y);
          minZ = std::min(minZ, z);
          maxZ = std::max(maxZ, z);
        }

    logger::info("Area from block {} {} {} to {} {} {}", minX, minY, minZ,
                 maxX, maxY, maxZ);
  } else
    scan(source_dir, biomes, selected);

  if (selected.empty()) {
    logger::error("None of the biomes found in the source world");
    return 1;
  }

  const std::set<ChunkCoordinates> missing =
      ungenerated(index, destination, selected);

  if (!missing.empty()) {
    const auto groups = areas(missing);

    logger::error("The biomes border {} chunks the source has not generated "
                  "but the target has, in {} areas; generate them in the "
                  "source and run again:",
                  missing.size(), groups.size());

    for (const auto &[size, center] : groups)
      logger::error("  {} chunks around block {} {}", size, (center.x << 4) + 8,
                    (center.z << 4) + 8);

    return 1;
  }

  size_t finished = 0;

  for (const auto &[pos, blocks] : selected)
    finished += finish_upgrade(destination, pos);

  if (finished)
    logger::info("Finished the upgrade the game started on {} chunks of the "
                 "target, with their former biomes spread per block",
                 finished);

  const std::set<ChunkCoordinates> upgrading =
      outdated(source, destination, selected);

  if (!upgrading.empty()) {
    const auto groups = areas(upgrading);

    logger::error("The biomes cover {} chunks the game has yet to upgrade in "
                  "the target to hold them, in {} areas; load them in the "
                  "game and run again:",
                  upgrading.size(), groups.size());

    for (const auto &[size, center] : groups)
      logger::error("  {} chunks around block {} {}", size, (center.x << 4) + 8,
                    (center.z << 4) + 8);

    return 1;
  }

  // The blocks to copy per chunk, and the ones of them the target holds something not natural at
  std::map<ChunkCoordinates, Blocks> to_copy, conflicting;
  std::map<std::string, size_t> found;
  size_t skipped = 0;

  for (const auto &[pos, sections] : selected) {
    nbt::NBT *to = destination.chunk(pos);

    // The chunks whose upgrade was just finished are held even when not fully generated, and are left for the game to generate like the missing ones
    if (!to || mcmap::Chunk::assert_chunk(*to) != mcmap::Chunk::FULL) {
      logger::debug("Chunk {} {} is missing from the target world, skipping it",
                    pos.x, pos.z);
      skipped++;
      continue;
    }

    if ((*to)["DataVersion"].get<int>() < SECTION_BIOMES) {
      logger::warn("Chunk {} {} predates 1.18 in the target world, skipping it",
                   pos.x, pos.z);
      skipped++;
      continue;
    }

    // Flowing water and lava are left out of the blocks, the target keeping its own there, but not out of the biomes
    Blocks kept = without_flows(*source.chunk(pos), sections);
    Blocks conflict = conflicts(*source.chunk(pos), *to, kept, found);

    if (!conflict.empty())
      conflicting.emplace(pos, std::move(conflict));
    to_copy.emplace(pos, std::move(kept));
  }

  if (!conflicting.empty()) {
    size_t total = 0;
    std::set<ChunkCoordinates> chunks;
    std::vector<std::pair<size_t, std::string>> ids;

    for (const auto &[pos, sections] : conflicting) {
      chunks.insert(pos);
      for (const auto &[Y, blocks] : sections)
        total += blocks.count();
    }

    for (const auto &[id, count] : found)
      ids.push_back({count, id});
    std::sort(ids.rbegin(), ids.rend());

    const auto groups = areas(chunks);

    logger::warn("The import would overwrite {} blocks of the target that are "
                 "not natural terrain, over {} chunks in {} areas:",
                 total, chunks.size(), groups.size());

    for (size_t i = 0; i < ids.size() && i < 10; i++)
      logger::warn("  {} {}", ids[i].first, ids[i].second);
    if (ids.size() > 10)
      logger::warn("  and {} other kinds of blocks", ids.size() - 10);

    for (const auto &[size, center] : groups)
      logger::warn("  {} chunks around block {} {}", size, (center.x << 4) + 8,
                   (center.z << 4) + 8);

    if (!overwrite) {
      overwrite = ask_overwrite();

      if (!overwrite) {
        logger::error("No answer to read; pass -overwrite or -keep to choose");
        return 1;
      }
    }

    if (!*overwrite) {
      for (const auto &[pos, sections] : conflicting)
        for (const auto &[Y, blocks] : sections)
          to_copy[pos][Y] &= ~blocks;

      logger::info("Keeping the {} blocks of the target, the biomes are still "
                   "imported there",
                   total);
    }
  }

  size_t copied = 0;

  for (const auto &[pos, kept] : to_copy) {
    nbt::NBT *to = destination.chunk(pos);
    const Blocks &sections = selected.at(pos);

    size_t count = 0;
    for (const auto &[Y, blocks] : kept)
      count += blocks.count();

    logger::debug("Chunk {} {}: copying {} blocks over {} sections", pos.x,
                  pos.z, count, sections.size());

    if (!copy_chunk(source, destination, pos, within(pos, kept)))
      return 1;

    // The entities of the source standing in the biomes, flowing fluids included, are added to the ones of the target
    if (entities)
      add_entities(source, source_entities, destination, destination_entities,
                   pos, within(pos, sections));

    if (!copy_biomes(*source.chunk(pos), *to, sections))
      return 1;

    copied += count;
  }

  logger::info("{} blocks over {} chunks to copy, {} chunks missing from the "
               "target skipped",
               copied, selected.size() - skipped, skipped);

  if (relight)
    erase_light_around(destination);

  if (dry_run) {
    logger::info("Dry run: {} chunks and {} entity chunks would be written",
                 destination.modified.size(),
                 destination_entities.modified.size());
    return 0;
  }

  if (!destination.save() || !destination_entities.save()) {
    logger::error("Writing the target world failed");
    return 1;
  }

  logger::info("Wrote {} chunks and {} entity chunks",
               destination.modified.size(),
               destination_entities.modified.size());
  return 0;
}
