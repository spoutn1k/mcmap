#include "../src/savefile.h"
#include "../src/worldloader.h"
#include <algorithm>
#include <cmath>
#include <logger.hpp>

std::string info =
    "Lists the coordinates of every block of the given type within a sphere of "
    "the given radius around a player, nearest first. The player is given by "
    "name or UUID, the block by its id, `minecraft:` being implied.";

namespace {

std::string lowercase(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), ::tolower);
  return s;
}

// Players' UUIDs are stored as 4 ints, most significant first
std::string uuid_string(const nbt::NBT &uuid) {
  const auto *parts = uuid.get<const nbt::NBT::tag_int_array_t *>();

  if (parts->size() != 4)
    return "";

  const uint32_t a = parts->at(0), b = parts->at(1), c = parts->at(2),
                 d = parts->at(3);

  return fmt::format("{:08x}-{:04x}-{:04x}-{:04x}-{:04x}{:08x}", a, b >> 16,
                     b & 0xffff, c >> 16, c & 0xffff, d);
}

// Names are not stored in the save: they are resolved through the cache of the players seen by the game, kept next to the world on a server and next to the saves folder on a client
std::string resolve_uuid(const fs::path &save, const std::string &player) {
  if (player.size() == 36 && player[8] == '-')
    return lowercase(player);

  fs::path cache = save.parent_path() / "usercache.json";
  if (!fs::exists(cache))
    cache = save.parent_path().parent_path() / "usercache.json";

  std::ifstream file(cache);
  const json entries = json::parse(file, nullptr, false);

  if (!entries.is_array()) {
    logger::error("Cannot read player names from {}", cache.string());
    return "";
  }

  for (const auto &entry : entries)
    if (lowercase(entry.value("name", "")) == lowercase(player))
      return lowercase(entry.value("uuid", ""));

  logger::error("Player {} not found in {}", player, cache.string());
  return "";
}

// The host of a singleplayer world is saved in level.dat, the others in their own file
bool read_player(const fs::path &save, const std::string &uuid,
                 nbt::NBT &player) {
  nbt::NBT level;

  if (nbt::parse(save / "level.dat", level) &&
      level["Data"].contains("Player")) {
    const nbt::NBT &host = level["Data"]["Player"];

    if (host.contains("UUID") && uuid_string(host["UUID"]) == uuid) {
      player = host;
      return true;
    }
  }

  // Player files moved from `playerdata` to `players/data` in 26.x
  for (const fs::path &folder :
       {save / "players" / "data", save / "playerdata"}) {
    const fs::path file = folder / (uuid + ".dat");

    if (fs::exists(file))
      return nbt::parse(file, player);
  }

  return false;
}

struct Match {
  int32_t x, y, z;
  double distance;
};

} // namespace

int main(int argc, char **argv) {
  auto logger = spdlog::stderr_color_mt("findBlock");
  spdlog::set_default_logger(logger);

  if (argc < 5 || std::atof(argv[4]) <= 0) {
    fmt::print(stderr, "Usage: {} <save> <player> <block> <radius>\n{}\n",
               argv[0], info);
    return 1;
  }

  std::error_code ec;
  const fs::path root = fs::canonical(argv[1], ec);
  const double radius = std::atof(argv[4]);

  std::string block = argv[3];
  if (block.find(':') == std::string::npos)
    block = "minecraft:" + block;

  SaveFile save(root);

  if (ec || !save.valid()) {
    logger::error("Cannot open save {}", argv[1]);
    return 1;
  }

  const std::string uuid = resolve_uuid(root, argv[2]);
  nbt::NBT player;

  if (uuid.empty())
    return 1;

  if (!read_player(root, uuid, player)) {
    logger::error("No data for player {} in {}", argv[2], root.string());
    return 1;
  }

  const nbt::NBT &pos = player["Pos"];
  const double px = pos[size_t(0)].get<double>(),
               py = pos[size_t(1)].get<double>(),
               pz = pos[size_t(2)].get<double>();

  Dimension dim(player.contains("Dimension")
                    ? player["Dimension"].get<std::string>()
                    : "minecraft:overworld");

  const fs::path region = save.region(dim);

  if (region.empty()) {
    logger::error("No terrain for dimension {}", dim.to_string());
    return 1;
  }

  logger::info("{} is at {:.1f} {:.1f} {:.1f} in {}", argv[2], px, py, pz,
               dim.to_string());

  // Block names are read from the section palettes, colors are not needed
  const Colors::Palette colors;
  Terrain::Data terrain(region, colors);
  std::vector<Match> matches;

  const int32_t minCX = CHUNK(int32_t(std::floor(px - radius))),
                maxCX = CHUNK(int32_t(std::floor(px + radius))),
                minCZ = CHUNK(int32_t(std::floor(pz - radius))),
                maxCZ = CHUNK(int32_t(std::floor(pz + radius)));

  for (int32_t cx = minCX; cx <= maxCX; cx++) {
    for (int32_t cz = minCZ; cz <= maxCZ; cz++) {
      const auto &chunk = terrain.chunkAt({cx, cz}, Map::NW, false);

      for (const auto &section : chunk.sections) {
        // Skip sections out of reach vertically, or without the block in their palette
        if (section.Y * 16 + 16 < py - radius || section.Y * 16 > py + radius)
          continue;

        std::vector<bool> wanted(section.palette.size());
        bool any = false;

        for (size_t i = 0; i < section.palette.size(); i++)
          any |= wanted[i] =
              section.palette[i]["Name"].get<std::string>() == block;

        if (!any)
          continue;

        for (uint8_t y = 0; y < 16; y++)
          for (uint8_t z = 0; z < 16; z++)
            for (uint8_t x = 0; x < 16; x++) {
              if (!wanted[section.block_at(x, y, z)])
                continue;

              const int32_t bx = cx * 16 + x, by = section.Y * 16 + y,
                            bz = cz * 16 + z;

              // Distance from the player to the center of the block
              const double distance =
                  std::hypot(bx + 0.5 - px, by + 0.5 - py, bz + 0.5 - pz);

              if (distance <= radius)
                matches.push_back({bx, by, bz, distance});
            }
      }

      terrain.free_chunk({cx, cz});
    }
  }

  std::sort(matches.begin(), matches.end(),
            [](const Match &a, const Match &b) {
              return a.distance < b.distance;
            });

  for (const auto &match : matches)
    fmt::print("{} {} {}\n", match.x, match.y, match.z);

  return 0;
}
