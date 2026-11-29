#include "./world.h"
#include <cmath>

nbt::NBT *chunk_list(nbt::NBT &chunk, const std::string &modern,
                     const std::string &legacy) {
  nbt::NBT &root = mcmap::Chunk::level(chunk);
  const std::string &key = chunk.contains("Level") ? legacy : modern;

  if (!root.contains(std::string(key)))
    return nullptr;

  return &root[key];
}

Section::block_array::value_type state_index(Section &section,
                                             const BlockState &state) {
  for (size_t i = 0; i < section.palette.size(); i++)
    if (section.palette[i] == state)
      return i;

  section.palette.push_back(state);
  return section.palette.size() - 1;
}

bool inside(const std::vector<BoundingBox> &boxes, int32_t x, int32_t y,
            int32_t z) {
  for (const auto &box : boxes)
    if (box.contains(x, y, z))
      return true;

  return false;
}

void transfer(nbt::NBT *source, nbt::NBT *target, const Selection &selected) {
  if (!source || !target)
    return;

  replace(source, target, [&](const nbt::NBT &entry) {
    return entry.contains("x") && entry.contains("y") && entry.contains("z") &&
           selected(entry["x"].get<int32_t>(), entry["y"].get<int32_t>(),
                    entry["z"].get<int32_t>());
  });
}

nbt::NBT *entity_list(Save &world, Save &entities, const ChunkCoordinates &pos,
                      bool create) {
  nbt::NBT &terrain = *world.chunk(pos);

  if (nbt::NBT *legacy = chunk_list(terrain, "Entities", "Entities"))
    return legacy;

  nbt::NBT *chunk = entities.chunk(pos);

  if (!chunk) {
    if (!create)
      return nullptr;

    nbt::NBT created(nbt::NBT::tag_compound_t(), "");
    created["DataVersion"] = terrain["DataVersion"];
    created["Position"] =
        nbt::NBT(std::vector<int32_t>({pos.x, pos.z}), "Position");
    chunk = &entities.chunks.emplace(pos, std::move(created)).first->second;
  }

  if (!chunk->contains("Entities"))
    (*chunk)["Entities"] = nbt::NBT(nbt::NBT::tag_list_t(), "Entities");

  return &(*chunk)["Entities"];
}

void copy_entities(Save &source, Save &source_entities, Save &destination,
                   Save &destination_entities, const ChunkCoordinates &pos,
                   const std::vector<BoundingBox> &boxes) {
  auto standing = [&](const nbt::NBT &entity) {
    if (!entity.contains("Pos"))
      return false;

    const auto *coordinates = entity["Pos"].get<const nbt::NBT::tag_list_t *>();

    return coordinates && coordinates->size() == 3 &&
           inside(boxes, int32_t(std::floor((*coordinates)[0].get<double>())),
                  int32_t(std::floor((*coordinates)[1].get<double>())),
                  int32_t(std::floor((*coordinates)[2].get<double>())));
  };

  const nbt::NBT *from = entity_list(source, source_entities, pos, false);
  const bool incoming =
      from && std::any_of(from->begin(), from->end(), standing);

  // Only create an entity chunk in the target if there is something to put in it
  nbt::NBT *to = entity_list(destination, destination_entities, pos, incoming);

  if (!to || !replace(from, to, standing))
    return;

  logger::debug("Chunk {} {}: copied entities", pos.x, pos.z);

  if (mcmap::Chunk::level(*destination.chunk(pos)).contains("Entities"))
    destination.modified.insert(pos);
  else
    destination_entities.modified.insert(pos);
}

void erase_light(nbt::NBT &chunk) {
  // The game loads the light it finds even when told it is not computed, so it is removed from every section, as the game does when erasing its cached data
  if (nbt::NBT *sections = chunk_list(chunk, "sections", "Sections"))
    for (auto &section : *sections) {
      section.erase("BlockLight");
      section.erase("SkyLight");
    }

  mcmap::Chunk::level(chunk)["isLightOn"] = nbt::NBT(int8_t(0), "isLightOn");
}

void erase_light_around(Save &world) {
  // Light travels 15 blocks at most, so it reaches into the 8 chunks around, diagonals included
  std::set<ChunkCoordinates> reached;

  for (const auto &pos : world.modified)
    for (int32_t dx = -1; dx <= 1; dx++)
      for (int32_t dz = -1; dz <= 1; dz++)
        reached.insert({pos.x + dx, pos.z + dz});

  for (const auto &pos : reached)
    if (nbt::NBT *chunk = world.chunk(pos)) {
      erase_light(*chunk);
      world.modified.insert(pos);
    }
}

bool copy_chunk(Save &source, Save &destination, const ChunkCoordinates &pos,
                const std::vector<BoundingBox> &boxes) {
  return copy_chunk(source, destination, pos,
                    [&boxes](int32_t x, int32_t y, int32_t z) {
                      return inside(boxes, x, y, z);
                    });
}

bool copy_chunk(Save &source, Save &destination, const ChunkCoordinates &pos,
                const Selection &selected) {
  nbt::NBT *from = source.chunk(pos), *to = destination.chunk(pos);

  const int source_version = (*from)["DataVersion"].get<int>();
  const int target_version = (*to)["DataVersion"].get<int>();

  if (source_version != target_version)
    logger::warn("Chunk {} {}: copying from DataVersion {} to {}", pos.x,
                 pos.z, source_version, target_version);

  nbt::NBT *from_sections = chunk_list(*from, "sections", "Sections");
  nbt::NBT *to_sections = chunk_list(*to, "sections", "Sections");

  if (!from_sections || !to_sections) {
    logger::error("Chunk {} {} has no sections", pos.x, pos.z);
    return false;
  }

  std::map<int8_t, const nbt::NBT *> source_sections;
  for (const auto &raw : *from_sections)
    if (raw.contains("Y"))
      source_sections[raw["Y"].get<int8_t>()] = &raw;

  auto *target_list = to_sections->get<nbt::NBT::tag_list_t *>();
  std::set<int8_t> created;

  // Coordinates of a block of the section at Y, given its index in the section
  const auto block = [&pos](const int8_t Y, const uint16_t index) {
    return std::array<int32_t, 3>{(pos.x << 4) + (index & 0x0f),
                                  (Y << 4) + (index >> 8),
                                  (pos.z << 4) + ((index >> 4) & 0x0f)};
  };

  // Whether one of the blocks of the section at Y is selected
  const auto touched = [&](const int8_t Y) {
    for (uint16_t index = 0; index < 4096; index++) {
      const auto [x, y, z] = block(Y, index);
      if (selected(x, y, z))
        return true;
    }

    return false;
  };

  // Sections absent from older chunks are filled with air, with the biomes of the source
  for (const auto &[Y, raw] : source_sections) {
    bool present = false;
    for (const auto &section : *target_list)
      present |= section.contains("Y") && section["Y"].get<int8_t>() == Y;

    if (present || !touched(Y))
      continue;

    nbt::NBT section(nbt::NBT::tag_compound_t(), "");
    section["Y"] = nbt::NBT(int8_t(Y), "Y");
    if (raw->contains("biomes"))
      section["biomes"] = (*raw)["biomes"];

    target_list->push_back(std::move(section));
    created.insert(Y);
  }

  for (auto &raw : *target_list) {
    if (!raw.contains("Y"))
      continue;

    const int8_t Y = raw["Y"].get<int8_t>();
    const bool fresh = created.count(Y);

    // The biomes of the created sections are still in the format of the source, and need to be written in the target's
    Section target(raw, fresh ? source_version : target_version);
    bool changed = fresh;

    // Sections without blocks are filled with air, and need it in their palette as the blocks point to the first entry
    if (target.palette.empty())
      target.palette.push_back(BlockState("minecraft:air"));

    auto source_raw = source_sections.find(Y);

    if (source_raw != source_sections.end()) {
      Section origin(*source_raw->second, source_version);

      for (uint16_t index = 0; index < 4096; index++) {
        const auto [x, y, z] = block(Y, index);

        if (!selected(x, y, z) || origin.palette.empty())
          continue;

        target.blocks[index] =
            state_index(target, origin.palette[origin.blocks[index]]);
        changed = true;
      }
    }

    if (changed && !target.to_nbt(raw, target_version))
      return false;
  }

  transfer(chunk_list(*from, "block_entities", "TileEntities"),
           chunk_list(*to, "block_entities", "TileEntities"), selected);
  transfer(chunk_list(*from, "block_ticks", "TileTicks"),
           chunk_list(*to, "block_ticks", "TileTicks"), selected);
  transfer(chunk_list(*from, "fluid_ticks", "LiquidTicks"),
           chunk_list(*to, "fluid_ticks", "LiquidTicks"), selected);

  // Have the game recompute the light and heightmaps of the chunk
  mcmap::Chunk::level(*to)["isLightOn"] = nbt::NBT(int8_t(0), "isLightOn");
  mcmap::Chunk::level(*to).erase("Heightmaps");

  destination.modified.insert(pos);
  return true;
}
