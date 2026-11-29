#include "../src/biome.h"
#include "./world.h"
#include <optional>
#include <queue>

// Biomes are stored in the sections since 1.18
#define SECTION_BIOMES 2836
// Biomes are stored per block instead of per cell of 4x4x4 blocks since 26.4
#define BLOCK_BIOMES 5131

// Vertical indexes of the sections of a chunk holding at least one of the biomes
std::set<int8_t> matching_sections(nbt::NBT &chunk,
                                   const std::set<std::string> &biomes) {
  std::set<int8_t> matching;
  nbt::NBT *sections = chunk_list(chunk, "sections", "Sections");

  if (!sections || chunk["DataVersion"].get<int>() < SECTION_BIOMES)
    return matching;

  for (const auto &raw : *sections) {
    if (!raw.contains("Y") || !raw.contains("biomes") ||
        !raw["biomes"].contains("palette"))
      continue;

    for (const auto &biome : raw["biomes"]["palette"])
      if (biomes.count(biome.get<std::string>()))
        matching.insert(raw["Y"].get<int8_t>());
  }

  return matching;
}

// Replace the biomes of the target sections by the source ones, in the format of the target
bool copy_biomes(nbt::NBT &from, nbt::NBT &to, const std::set<int8_t> &Ys) {
  const int source_version = from["DataVersion"].get<int>(),
            target_version = to["DataVersion"].get<int>();
  std::map<int8_t, const nbt::NBT *> source_sections;

  for (const auto &raw : *chunk_list(from, "sections", "Sections"))
    if (raw.contains("Y") && raw.contains("biomes"))
      source_sections[raw["Y"].get<int8_t>()] = &raw;

  for (auto &raw : *chunk_list(to, "sections", "Sections")) {
    if (!raw.contains("Y"))
      continue;

    auto origin = source_sections.find(raw["Y"].get<int8_t>());

    if (origin == source_sections.end() || !Ys.count(origin->first))
      continue;

    Section target(raw, target_version);
    const Section source(*origin->second, source_version);
    target.biomes = source.biomes;
    target.biome_palette = source.biome_palette;

    if (!target.to_nbt(raw, target_version))
      return false;
  }

  return true;
}

// Sections holding the biomes in each chunk of the source, read on demand; std::nullopt for the chunks missing or not fully generated
struct Index {
  Save &world;
  const std::set<std::string> &biomes;
  std::map<ChunkCoordinates, std::optional<std::set<int8_t>>> cache;

  const std::optional<std::set<int8_t>> &
  operator()(const ChunkCoordinates &pos) {
    auto query = cache.find(pos);

    if (query == cache.end()) {
      nbt::NBT chunk;
      std::optional<std::set<int8_t>> matching;

      if (world.region(pos).get_chunk(pos, chunk) &&
          mcmap::Chunk::assert_chunk(chunk) == mcmap::Chunk::FULL)
        matching = matching_sections(chunk, biomes);

      query = cache.emplace(pos, std::move(matching)).first;
    }

    return query->second;
  }
};

// Every section holding the biomes in the source
void scan(const fs::path &directory, const std::set<std::string> &biomes,
          std::map<ChunkCoordinates, std::set<int8_t>> &selected) {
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

        std::set<int8_t> Ys = matching_sections(chunk, biomes);
        if (!Ys.empty())
          selected.emplace(pos, std::move(Ys));
      }
    }
  }
}

// The sections holding the biomes connected to the ones in the column at `start`, through their faces; returns false if the column holds none of the biomes
bool flood(Index &index, const ChunkCoordinates &start,
           std::map<ChunkCoordinates, std::set<int8_t>> &selected) {
  const auto &column = index(start);

  if (!column || column->empty())
    return false;

  std::queue<std::pair<ChunkCoordinates, int8_t>> queue;

  for (const int8_t Y : *column) {
    selected[start].insert(Y);
    queue.push({start, Y});
  }

  while (!queue.empty()) {
    const auto [pos, Y] = queue.front();
    queue.pop();

    const std::pair<ChunkCoordinates, int8_t> neighbours[] = {
        {{pos.x + 1, pos.z}, Y}, {{pos.x - 1, pos.z}, Y},
        {{pos.x, pos.z + 1}, Y}, {{pos.x, pos.z - 1}, Y},
        {pos, int8_t(Y + 1)},    {pos, int8_t(Y - 1)}};

    for (const auto &[next, nextY] : neighbours) {
      const auto &matching = index(next);

      if (matching && matching->count(nextY) &&
          selected[next].insert(nextY).second)
        queue.push({next, nextY});
    }
  }

  return true;
}

// The chunks missing from the source next to the selected ones, past which the biomes may go on; the ones the target is missing too are left out, as they would not be copied and the target generates them itself
std::set<ChunkCoordinates>
ungenerated(Index &index, Save &destination,
            const std::map<ChunkCoordinates, std::set<int8_t>> &selected) {
  std::set<ChunkCoordinates> missing;

  for (const auto &[pos, Ys] : selected)
    for (const ChunkCoordinates next : {ChunkCoordinates{pos.x + 1, pos.z},
                                        ChunkCoordinates{pos.x - 1, pos.z},
                                        ChunkCoordinates{pos.x, pos.z + 1},
                                        ChunkCoordinates{pos.x, pos.z - 1}})
      if (!index(next) && destination.chunk(next))
        missing.insert(next);

  return missing;
}

// Finish the upgrade the game started on a chunk saved before 26.4, left waiting for its biomes to be generated again per block: they are spread from the cells the game kept instead. Returns false if the chunk is not waiting for this alone, the chunk being then partly modified.
bool finish_upgrade(nbt::NBT &chunk) {
  if (!chunk.is_compound() || !chunk.contains("retrogen") ||
      chunk["DataVersion"].get<int>() < BLOCK_BIOMES)
    return false;

  const nbt::NBT &retrogen = chunk["retrogen"];

  if (!retrogen.contains("target_status") ||
      !retrogen.contains("statuses_to_rerun") ||
      retrogen["statuses_to_rerun"].size() != 1 ||
      retrogen["statuses_to_rerun"][0].get<std::string>() != "minecraft:biomes")
    return false;

  // A chunk being generated holds its entities, which the full ones keep in the entity regions
  if (chunk.contains("entities") && chunk["entities"].size())
    return false;

  nbt::NBT *sections = chunk_list(chunk, "sections", "Sections");
  if (!sections)
    return false;

  for (auto &raw : *sections) {
    if (!raw.contains("Y") || !raw.contains("noise_biomes"))
      continue;

    const nbt::NBT cells(nbt::NBT::tag_compound_t(
        {{"Y", raw["Y"]}, {"biomes", raw["noise_biomes"]}}));

    if (!Section(cells, BLOCK_BIOMES - 1)
             .to_nbt(raw, chunk["DataVersion"].get<int>()))
      return false;

    raw.erase("noise_biomes");
  }

  chunk["status"] = nbt::NBT(retrogen["target_status"].get<std::string>(),
                             "status");
  chunk.erase("retrogen");
  chunk.erase("entities");
  return true;
}

// The selected chunks of the target the game has yet to upgrade to hold the biomes of the source per block: saved before 26.4, or upgraded but left with more to generate than their biomes
std::set<ChunkCoordinates>
outdated(Save &source, Save &destination,
         const std::map<ChunkCoordinates, std::set<int8_t>> &selected) {
  std::set<ChunkCoordinates> chunks;

  for (const auto &[pos, Ys] : selected) {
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
             "[X Z]\n\n"
             "Copy the sections (16x16x16 blocks) of the SOURCE world holding "
             "one of the\nbiomes to the same position in the TARGET world, "
             "which is modified in place:\nblocks, biomes, block entities and "
             "ticks, but not entities. With a block position\nX Z, only copy the "
             "area of the biomes found there, as far as its sections touch.\n"
             "Nothing is copied if the biomes border chunks the SOURCE has not "
             "generated\nbut the TARGET has, or cover chunks of the TARGET the "
             "game has yet to upgrade\nto hold them.\n\n"
             "  -biome NAME        biome to import, as minecraft:sulfur_caves; "
             "repeatable\n"
             "  -dim[ension] NAME  dimension to use; default is overworld\n"
             "  -n                 dry run, do not write anything\n"
             "  -v[erbose]         toggle debug mode\n",
             binary);
}

int main(int argc, char **argv) {
  auto logger = spdlog::stderr_color_mt("biomeMover");
  spdlog::set_default_logger(logger);

  Dimension dim("overworld");
  std::set<std::string> biomes;
  bool dry_run = false;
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
    else if (option == "-v" || option == "-verbose")
      logger::set_level(spdlog::level::debug);
    else if (option == "-h" || option == "-help") {
      usage(argv[0]);
      return 0;
    } else
      positional.push_back(option);
  }

  const bool targeted = positional.size() == 4;

  if ((positional.size() != 2 && !targeted) || biomes.empty() ||
      (targeted && (!isNumeric(positional[2].c_str()) ||
                    !isNumeric(positional[3].c_str())))) {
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

  Save source(source_dir), destination(target_dir);

  // Find the sections without keeping the source chunks in memory: only the selected ones are loaded again below
  std::map<ChunkCoordinates, std::set<int8_t>> selected;
  Index index{source, biomes, {}};

  if (targeted) {
    const int32_t X = atoi(positional[2].c_str()),
                  Z = atoi(positional[3].c_str());
    if (!flood(index, {X >> 4, Z >> 4}, selected)) {
      logger::error("None of the biomes found in the source at {} {}", X, Z);
      return 1;
    }

    int32_t minX = INT32_MAX, minZ = INT32_MAX, maxX = INT32_MIN,
            maxZ = INT32_MIN, minY = INT32_MAX, maxY = INT32_MIN;
    for (const auto &[pos, Ys] : selected) {
      minX = std::min(minX, pos.x);
      maxX = std::max(maxX, pos.x);
      minZ = std::min(minZ, pos.z);
      maxZ = std::max(maxZ, pos.z);
      minY = std::min<int32_t>(minY, *Ys.begin());
      maxY = std::max<int32_t>(maxY, *Ys.rbegin());
    }

    logger::info("Area from block {} {} {} to {} {} {}", minX << 4, minY << 4,
                 minZ << 4, (maxX << 4) + 15, (maxY << 4) + 15,
                 (maxZ << 4) + 15);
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

  for (const auto &[pos, Ys] : selected) {
    nbt::NBT chunk;

    if (!destination.chunk(pos) &&
        destination.region(pos).get_chunk(pos, chunk) &&
        finish_upgrade(chunk)) {
      destination.chunks[pos] = std::move(chunk);
      finished++;
    }
  }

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

  size_t sections = 0, skipped = 0;

  for (const auto &[pos, Ys] : selected) {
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

    std::vector<BoundingBox> boxes;
    for (const int8_t Y : Ys)
      boxes.push_back({pos.x << 4, Y << 4, pos.z << 4, (pos.x << 4) + 15,
                       (Y << 4) + 15, (pos.z << 4) + 15});

    logger::debug("Chunk {} {}: copying {} sections", pos.x, pos.z, Ys.size());

    if (!copy_chunk(source, destination, pos, boxes))
      return 1;

    if (!copy_biomes(*source.chunk(pos), *to, Ys))
      return 1;

    sections += Ys.size();
  }

  logger::info("{} sections over {} chunks to copy, {} chunks missing from "
               "the target skipped",
               sections, selected.size() - skipped, skipped);

  if (dry_run) {
    logger::info("Dry run: {} chunks would be written",
                 destination.modified.size());
    return 0;
  }

  if (!destination.save()) {
    logger::error("Writing the target world failed");
    return 1;
  }

  logger::info("Wrote {} chunks", destination.modified.size());
  return 0;
}
