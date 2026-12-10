#include "../section.h"
#include <stdint.h>

namespace mcmap {
namespace versions {
namespace block_states_versions {
void post116(const uint8_t, const std::vector<int64_t> *,
             Section::block_array &);

void pre116(const uint8_t, const std::vector<int64_t> *,
            Section::block_array &);
} // namespace block_states_versions

namespace init_versions {
void v1628(Section *, const nbt::NBT &);

void v2534(Section *, const nbt::NBT &);

void v2840(Section *, const nbt::NBT &);

void v3100(Section *, const nbt::NBT &);

void v5009(Section *, const nbt::NBT &);

void catchall(Section *, const nbt::NBT &);
} // namespace init_versions

namespace biomes_versions {
void v2836(Section *, const nbt::NBT &, const Section::biome_filter &);

void v5131(Section *, const nbt::NBT &, const Section::biome_filter &);

void catchall(Section *, const nbt::NBT &, const Section::biome_filter &);
} // namespace biomes_versions
} // namespace versions
} // namespace mcmap
