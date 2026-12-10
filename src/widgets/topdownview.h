#pragma once

#include "../topdown.h"
#include <QImage>
#include <QThread>
#include <QWidget>
#include <cmath>
#include <map>
#include <optional>
#include <set>

class QAction;
class QMenu;

// A top-down map of terrain with north on top, to pan and zoom with a mouse or a trackpad and to select an area on by dragging with Shift held, with the chunk and region grids, the boxes of the pieces of the structures of the kinds shown, the X and Z axes, the area selected, and the block, biome and structures under the cursor drawn over it; it draws its map in the background itself, for embedding it to only take a call to load, and its layers and the biomes it looks for below the top are picked with the menus of its actions, for the window holding it to put them in its menu bar
class TopDownView : public QWidget {
  Q_OBJECT

public:
  explicit TopDownView(QWidget *parent = nullptr);
  ~TopDownView();

  // Draw the terrain of a region folder within the area in the background, showing each region as soon as it is drawn and framing the area right away to look around while it loads
  void load(const fs::path &regionDir, const World::Coordinates &);
  // Zoom and center the view for the area to fill it
  void frame(const World::Coordinates &);
  // Show an area as selected, without emitting selected; an undefined area clears the selection
  void setSelection(const World::Coordinates &);

signals:
  // Emitted once an area is dragged on the map, with the blocks it holds
  void selected(const World::Coordinates &);

protected:
  bool event(QEvent *) override;
  void paintEvent(QPaintEvent *) override;
  void resizeEvent(QResizeEvent *) override;
  void wheelEvent(QWheelEvent *) override;
  void mousePressEvent(QMouseEvent *) override;
  void mouseMoveEvent(QMouseEvent *) override;
  void mouseReleaseEvent(QMouseEvent *) override;
  void leaveEvent(QEvent *) override;

private:
  // The map of a region, with its cells as pixels
  struct Tile {
    mcmap::TopDownMap map;
    QImage image;
  };

  // The regions drawn, by region coordinates
  std::map<mcmap::Chunk::coordinates, Tile> tiles;

  // Screen pixels per block, and where the north-west corner of the block 0 0 is on screen
  double zoom = 1;
  QPointF offset;

  // The position of the cursor, unset out of the view, and its last one while dragging the view
  std::optional<QPointF> cursor, drag;

  // The blocks selected, undefined for none, and the block the selection is dragged from while dragging it
  World::Coordinates selection;
  std::optional<QPoint> anchor;

  // The region folder and the area of the last call to load, drawn again when the biomes looked for change
  fs::path loadedDir;
  World::Coordinates loadedArea;

  // The map being drawn and its progress in regions; maps drawn earlier are stopped and dropped
  QThread *loading = nullptr;
  int regionsDone = 0, regionsTotal = 0;

  // The menu showing or hiding the structures by kind, with an action per kind met in the regions drawn, all checked by default
  QMenu *structuresMenu;
  // The action of each kind of structure met in the regions drawn, by id
  std::map<std::string, QAction *> structureKinds;
  // The ids of the kinds of structures hidden, still hidden in the maps of later calls to load
  std::set<std::string> hiddenStructures;

  // The menu picking the biomes to look for below the top, with an action per biome met at any height in the regions drawn, none checked by default
  QMenu *biomesMenu;
  // The action of each biome met in the regions drawn and of each biome looked for, by id
  std::map<std::string, QAction *> biomeKinds;
  // The ids of the biomes looked for, still looked for in the maps of later calls to load
  std::set<std::string> wantedBiomes;

  QPointF toScreen(const QPointF &block) const { return offset + block * zoom; }
  QPointF toBlock(const QPointF &screen) const { return (screen - offset) / zoom; }
  // The block under a point of the screen
  QPoint blockAt(const QPointF &screen) const {
    const QPointF block = toBlock(screen);
    return QPoint(std::floor(block.x()), std::floor(block.y()));
  }

  // Draw the map of the last call to load in the background, looking for the biomes wanted; the regions drawn before stay shown until drawn again
  void scan();
  // Zoom by a factor, keeping the block under the anchor in place
  void zoomAt(const QPointF &anchor, double factor);
  // Draw lines every step blocks, fading them in as they get further apart on screen
  void drawGrid(QPainter &, int step, QColor) const;
  // List a kind of structure in the menu, sorted by id, the first time it is met
  void addStructureKind(const std::string &id);
  // List a biome in the menu, sorted by id, the first time it is met
  void addBiome(const std::string &id);
  // Whether the structures are shown, once zoomed in enough
  bool structuresShown() const;
  // Draw the boxes of the pieces of the structures of the regions drawn, seen from above, fading them in as chunks get wider on screen
  void drawStructures(QPainter &) const;
  // Draw the outline of the blocks selected
  void drawSelection(QPainter &) const;
  // Draw the progress of the map and the block under the cursor in the bottom left corner
  void drawReadout(QPainter &) const;
  // The biome of a block, from the map of its region; empty out of the regions drawn or where they were left empty
  QString biomeAt(int32_t x, int32_t z) const;
  // The Y the biome of a block was found at, from the map of its region, when it is one of the biomes the region was drawn looking for
  std::optional<int16_t> foundAt(int32_t x, int32_t z) const;
  // The ids of the structures of the kinds shown with pieces holding blocks of a column, from the maps of all the regions drawn as pieces reach out of their region
  QStringList structuresAt(int32_t x, int32_t z) const;
};
