#pragma once

#include "../src/region.h"
#include "../src/savefile.h"
#include "../src/structure.h"
#include <algorithm>
#include <functional>
#include <logger.hpp>
#include <map>
#include <set>

// Biomes are stored in the sections since 1.18
#define SECTION_BIOMES 2836
// Biomes are stored per block instead of per cell of 4x4x4 blocks since 26.4
#define BLOCK_BIOMES 5131

using mcmap::BoundingBox;
using ChunkCoordinates = mcmap::Chunk::coordinates;

// Whether the block at the coordinates x y z is to be copied
using Selection = std::function<bool(int32_t, int32_t, int32_t)>;

// A world's chunks, read from and written back to its region files; `terrain` is unset for the entity regions, whose chunks hold no blocks
struct Save {
  fs::path directory;
  bool terrain;
  std::map<std::pair<int32_t, int32_t>, Region> regions;
  std::map<ChunkCoordinates, nbt::NBT> chunks;
  std::set<ChunkCoordinates> modified;

  explicit Save(const fs::path &dir, bool terrain = true)
      : directory(dir), terrain(terrain) {}

  Region &region(const ChunkCoordinates &pos) {
    const auto key = std::make_pair(REGION(pos.x), REGION(pos.z));
    auto query = regions.find(key);

    if (query == regions.end())
      query = regions
                  .emplace(key, Region(directory /
                                       fmt::format("r.{}.{}.mca", key.first,
                                                   key.second)))
                  .first;

    return query->second;
  }

  // Returns nullptr if the chunk does not exist or is not fully generated
  nbt::NBT *chunk(const ChunkCoordinates &pos) {
    auto query = chunks.find(pos);

    if (query == chunks.end()) {
      nbt::NBT data;

      if (!region(pos).get_chunk(pos, data) ||
          (terrain ? mcmap::Chunk::assert_chunk(data) != mcmap::Chunk::FULL
                   : data.is_end()))
        return nullptr;

      query = chunks.emplace(pos, std::move(data)).first;
    }

    return &query->second;
  }

  bool save() {
    // The entity regions are only created once an entity is saved in the dimension
    std::error_code error;
    if (!modified.empty() && !fs::create_directories(directory, error) &&
        error) {
      logger::error("Creating `{}` failed: {}", directory.string(),
                    error.message());
      return false;
    }

    for (const auto &pos : modified) {
      logger::debug("Writing chunk {} {}", pos.x, pos.z);

      if (!region(pos).add_chunk(pos, chunks[pos]))
        return false;
    }

    return true;
  }
};

// List `modern` of a chunk, or `legacy` in the `Level` compound before 1.18; nullptr if missing
nbt::NBT *chunk_list(nbt::NBT &chunk, const std::string &modern,
                     const std::string &legacy);

// Index of a block state in a section's palette, added if missing
Section::block_array::value_type state_index(Section &section,
                                             const BlockState &state);

bool inside(const std::vector<BoundingBox> &boxes, int32_t x, int32_t y,
            int32_t z);

// Replace the entries of the list `target` matching `selected` by the ones of the list `source`, which can be missing; returns whether `target` changed
template <typename Predicate>
bool replace(const nbt::NBT *source, nbt::NBT *target, Predicate selected) {
  auto *entries = target->get<nbt::NBT::tag_list_t *>();
  const size_t size = entries->size();

  entries->erase(std::remove_if(entries->begin(), entries->end(), selected),
                 entries->end());
  bool changed = entries->size() != size;

  if (source)
    for (const auto &entry : *source->get<const nbt::NBT::tag_list_t *>())
      if (selected(entry)) {
        entries->push_back(entry);
        changed = true;
      }

  return changed;
}

// Replace the positioned entries (block entities, ticks) of `target` at the selected blocks by the ones of `source`
void transfer(nbt::NBT *source, nbt::NBT *target, const Selection &selected);

// Entity list of a chunk: in the terrain chunk before 1.17, then in a chunk of the entity regions, created if missing when `create` is set
nbt::NBT *entity_list(Save &world, Save &entities, const ChunkCoordinates &pos,
                      bool create);

// Replace the entities of the target chunk standing inside the boxes by the ones of the source chunk; riders are stored in their mount and move with it
void copy_entities(Save &source, Save &source_entities, Save &destination,
                   Save &destination_entities, const ChunkCoordinates &pos,
                   const std::vector<BoundingBox> &boxes);

// Replace the entities of the target chunk standing in the selected blocks by the ones of the source chunk, as above
void copy_entities(Save &source, Save &source_entities, Save &destination,
                   Save &destination_entities, const ChunkCoordinates &pos,
                   const Selection &selected);

// Add to the target chunk the entities of the source chunk standing in the selected blocks, keeping the ones of the target; an entity whose UUID the target already holds is not added again
void add_entities(Save &source, Save &source_entities, Save &destination,
                  Save &destination_entities, const ChunkCoordinates &pos,
                  const Selection &selected);

// Remove the light stored in a chunk for the game to compute it again, as it would otherwise keep the light of blocks no longer there
void erase_light(nbt::NBT &chunk);

// Erase the light of the modified chunks and of the chunks around them, which the light of their former blocks can reach, marking those modified
void erase_light_around(Save &world);

// Copy the selected blocks of the source chunk to the target chunk, in the target's format, with their block entities and ticks
bool copy_chunk(Save &source, Save &destination, const ChunkCoordinates &pos,
                const Selection &selected);

// Copy the blocks of the source chunk inside the boxes to the target chunk, as above
bool copy_chunk(Save &source, Save &destination, const ChunkCoordinates &pos,
                const std::vector<BoundingBox> &boxes);

// Finish the upgrade the game started on a chunk saved before 26.4, left waiting for its biomes to be generated again per block: they are spread from the cells the game kept instead. Returns false if the chunk is not waiting for this alone, the chunk being then partly modified.
bool finish_upgrade(nbt::NBT &chunk);

// Finish the upgrade of the chunk at the position if the world holds it waiting for it, as above, keeping it with the chunks of the world to write; returns whether it was finished
bool finish_upgrade(Save &world, const ChunkCoordinates &pos);
