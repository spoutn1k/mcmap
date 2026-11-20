#include "../structure.h"
#include <2DCoordinates.hpp>
#include <nbt/nbt.hpp>

namespace mcmap {
namespace versions {
namespace structures_versions {
void read_pieces(const nbt::NBT &start, std::vector<BoundingBox> &);
void v2844(const nbt::NBT &, std::vector<BoundingBox> &,
           std::vector<Coordinates> &);
void v1628(const nbt::NBT &, std::vector<BoundingBox> &,
           std::vector<Coordinates> &);
void catchall(const nbt::NBT &, std::vector<BoundingBox> &,
              std::vector<Coordinates> &);
} // namespace structures_versions

namespace starts_versions {
void v2844(const nbt::NBT &, std::vector<Structure> &);
void v1628(const nbt::NBT &, std::vector<Structure> &);
void catchall(const nbt::NBT &, std::vector<Structure> &);
} // namespace starts_versions
} // namespace versions
} // namespace mcmap
