#include "topdownview.h"
#include <QAction>
#include <QFontDatabase>
#include <QMenu>
#include <QNativeGestureEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSignalBlocker>
#include <QWheelEvent>
#include <cmath>
#include <mutex>

// Zoom limits in screen pixels per block: a region at least 2 pixels wide, a block at most 64
const double MIN_ZOOM = 1.0 / 256, MAX_ZOOM = 64;
// Grid lines show once this many pixels apart on screen, and are fully drawn when 4 times as far
const double GRID_SPACING = 8;
// Structures show once a chunk is 2 pixels wide on screen, and are fully drawn when 4 times as wide
const double STRUCTURE_ZOOM = 2.0 / 16;

// Draws a map in a thread of its own, as reading the chunks takes a while
class TopDownLoader : public QThread {
  Q_OBJECT

public:
  const fs::path regionDir;
  const World::Coordinates area;
  const std::set<std::string> wanted;

  TopDownLoader(const fs::path &regionDir, const World::Coordinates &area,
                const std::set<std::string> &wanted, QObject *parent)
      : QThread(parent), regionDir(regionDir), area(area), wanted(wanted) {
    // Chunk loading uses large stack buffers; secondary threads only get 512K of stack on macOS, so match the 8M of the main thread
    setStackSize(8 * 1024 * 1024);
  }

  // The maps of the regions drawn since the last call
  std::vector<mcmap::TopDownMap> take() {
    std::lock_guard<std::mutex> lock(mutex);
    return std::exchange(drawn, {});
  }

  void run() override {
    // Drawing stops once interrupted, as the map is no longer wanted
    mcmap::topdown_regions(
        regionDir, area, wanted,
        [this](mcmap::TopDownMap &&map) {
          std::lock_guard<std::mutex> lock(mutex);
          drawn.push_back(std::move(map));
          return !isInterruptionRequested();
        },
        [this](int done, int total, Progress::Action) {
          emit progress(done, total);
        });
  }

signals:
  // Emitted after each region drawn, its map ready to take
  void progress(int, int);

private:
  // The maps drawn and not taken yet, shared with the thread of the view
  std::mutex mutex;
  std::vector<mcmap::TopDownMap> drawn;
};

// The cells of a map as pixels, transparent for the cells left empty
static QImage pixels(const mcmap::TopDownMap &map) {
  // The color of each biome by its index in the cells
  std::vector<QRgb> colors = {0};

  for (const auto &biome : map.biomes) {
    const Colors::Color color = mcmap::biomeColor(biome);
    // While looking for biomes, the cells where none was found show the biome at the top faintly
    const int alpha = map.wanted.empty() || map.wanted.count(biome)
                          ? color.ALPHA
                          : color.ALPHA / 4;

    colors.push_back(qPremultiply(qRgba(color.R, color.G, color.B, alpha)));
  }

  const size_t width = map.width(), height = map.height();
  QImage image(width, height, QImage::Format_ARGB32_Premultiplied);

  for (size_t z = 0; z < height; z++) {
    QRgb *line = reinterpret_cast<QRgb *>(image.scanLine(z));

    for (size_t x = 0; x < width; x++)
      line[x] = colors[map.cells[z * width + x]];
  }

  return image;
}

// The columns of blocks between two opposite corners, both included; the Y bounds are left undefined
static World::Coordinates columns(const QPoint &a, const QPoint &b) {
  World::Coordinates area;

  area.minX = std::min(a.x(), b.x());
  area.maxX = std::max(a.x(), b.x());
  area.minZ = std::min(a.y(), b.y());
  area.maxZ = std::max(a.y(), b.y());

  return area;
}

// List an action in a menu with the ones of a map of them by id, before the first one following it or last
static void insertSorted(QMenu *menu, std::map<std::string, QAction *> &actions,
                         const std::string &id, QAction *action) {
  const auto next = actions.upper_bound(id);
  menu->insertAction(next == actions.end() ? nullptr : next->second, action);
  actions[id] = action;
}

TopDownView::TopDownView(QWidget *parent) : QWidget(parent) {
  // The block under the cursor is shown when hovering, not only when dragging
  setMouseTracking(true);
  setCursor(Qt::CrossCursor);
  // Coordinates keep their width as they change in monospace
  setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));

  // The kinds of structures are listed below the items checking or unchecking them all, as they are met
  structuresMenu = new QMenu("Structures", this);

  auto checkAll = [this](bool checked) {
    for (const auto &kind : structureKinds)
      kind.second->setChecked(checked);
  };

  structuresMenu->addAction("Show all", this, [checkAll] { checkAll(true); });
  structuresMenu->addAction("Hide all", this, [checkAll] { checkAll(false); });
  structuresMenu->addSeparator();
  addAction(structuresMenu->menuAction());

  // The biomes to look for are listed below the item clearing them, as they are met; the map is drawn again once, not for each biome unchecked
  biomesMenu = new QMenu("Biomes", this);

  biomesMenu->addAction("Clear", this, [this] {
    if (wantedBiomes.empty())
      return;

    wantedBiomes.clear();

    for (const auto &kind : biomeKinds) {
      const QSignalBlocker blocker(kind.second);
      kind.second->setChecked(false);
    }

    scan();
  });

  biomesMenu->addSeparator();
  addAction(biomesMenu->menuAction());
}

TopDownView::~TopDownView() {
  // Qt aborts when deleting loaders with the view while they run, so stop them and wait for the regions they are drawing
  for (QThread *loader : findChildren<QThread *>(Qt::FindDirectChildrenOnly)) {
    loader->requestInterruption();
    loader->wait();
  }
}

void TopDownView::load(const fs::path &regionDir,
                       const World::Coordinates &area) {
  loadedDir = regionDir;
  loadedArea = area;

  // The regions shown are of other terrain, possibly another save, which may not hold the same kinds of structures nor the same biomes
  tiles.clear();

  for (const auto &kind : structureKinds)
    delete kind.second;

  structureKinds.clear();

  for (const auto &kind : biomeKinds)
    delete kind.second;

  biomeKinds.clear();

  // The biomes looked for stay listed, to stop looking for them in terrain not holding them
  for (const std::string &biome : wantedBiomes)
    addBiome(biome);

  frame(area);
  scan();
}

void TopDownView::scan() {
  auto *loader =
      new TopDownLoader(loadedDir, loadedArea, wantedBiomes, this);

  connect(loader, &TopDownLoader::progress, this,
          [this, loader](int done, int total) {
            if (loader != loading)
              return;

            for (mcmap::TopDownMap &map : loader->take()) {
              const mcmap::Chunk::coordinates region = {
                  REGION(CHUNK(map.map.minX)), REGION(CHUNK(map.map.minZ))};
              QImage image = pixels(map);

              for (const mcmap::Structure &structure : map.structures)
                addStructureKind(structure.id);

              for (const std::string &biome : map.biomes)
                addBiome(biome);

              tiles[region] = {std::move(map), std::move(image)};
            }

            regionsDone = done;
            regionsTotal = total;
            update();
          });

  connect(loader, &QThread::finished, this, [this, loader] {
    if (loader == loading) {
      loading = nullptr;
      update();
    }

    loader->deleteLater();
  });

  if (loading)
    loading->requestInterruption();

  loading = loader;
  regionsDone = regionsTotal = 0;
  loader->start();
}

void TopDownView::frame(const World::Coordinates &area) {
  if (area.isUndefined())
    return;

  const QPointF size(double(area.maxX) - area.minX + 1,
                     double(area.maxZ) - area.minZ + 1);
  const QPointF center = QPointF(area.minX, area.minZ) + size / 2;

  zoom = std::clamp(std::min(width() / size.x(), height() / size.y()),
                    MIN_ZOOM, MAX_ZOOM);
  offset = QPointF(width(), height()) / 2 - center * zoom;
  update();
}

void TopDownView::setSelection(const World::Coordinates &area) {
  selection = area;
  update();
}

void TopDownView::zoomAt(const QPointF &anchor, double factor) {
  const double next = std::clamp(zoom * factor, MIN_ZOOM, MAX_ZOOM);

  offset = anchor - (anchor - offset) * (next / zoom);
  zoom = next;
  update();
}

bool TopDownView::event(QEvent *event) {
  // Pinching a trackpad zooms around the fingers
  if (event->type() == QEvent::NativeGesture) {
    const auto *gesture = static_cast<QNativeGestureEvent *>(event);

    if (gesture->gestureType() == Qt::ZoomNativeGesture) {
      zoomAt(gesture->position(), 1 + gesture->value());
      return true;
    }
  }

  return QWidget::event(event);
}

void TopDownView::wheelEvent(QWheelEvent *event) {
  // Trackpads scroll in phases and pan the view, mouse wheels scroll without and zoom it around the cursor, a notch being a quarter of a doubling
  if (event->phase() != Qt::NoScrollPhase) {
    offset += event->pixelDelta();
    update();
  } else
    zoomAt(event->position(), std::pow(2.0, event->angleDelta().y() / 480.0));
}

void TopDownView::mousePressEvent(QMouseEvent *event) {
  if (event->button() != Qt::LeftButton)
    return;

  // Dragging with Shift held selects the blocks dragged over, starting with the one pressed
  if (event->modifiers() & Qt::ShiftModifier) {
    anchor = blockAt(event->position());
    selection = columns(*anchor, *anchor);
    update();
    return;
  }

  drag = event->position();
  setCursor(Qt::ClosedHandCursor);
}

void TopDownView::mouseMoveEvent(QMouseEvent *event) {
  if (anchor)
    selection = columns(*anchor, blockAt(event->position()));

  if (drag) {
    offset += event->position() - *drag;
    drag = event->position();
  }

  cursor = event->position();
  update();
}

void TopDownView::mouseReleaseEvent(QMouseEvent *event) {
  if (event->button() != Qt::LeftButton)
    return;

  if (anchor) {
    anchor.reset();
    emit selected(selection);
    return;
  }

  drag.reset();
  setCursor(Qt::CrossCursor);
}

void TopDownView::leaveEvent(QEvent *) {
  cursor.reset();
  update();
}

void TopDownView::resizeEvent(QResizeEvent *event) {
  // The center of the view stays in place
  if (event->oldSize().isValid()) {
    const QSize change = event->size() - event->oldSize();
    offset += QPointF(change.width(), change.height()) / 2;
  }
}

void TopDownView::paintEvent(QPaintEvent *) {
  QPainter painter(this);
  painter.fillRect(rect(), palette().color(QPalette::Dark));

  // The regions in view, scaled without smoothing for each cell to stay a sharp square
  for (const auto &region : tiles) {
    const World::Coordinates &area = region.second.map.map;
    const QRectF target(
        toScreen(QPointF(CELL(area.minX), CELL(area.minZ)) * 4),
        toScreen(QPointF(CELL(area.maxX) + 1, CELL(area.maxZ) + 1) * 4));

    if (target.intersects(rect()))
      painter.drawImage(target, region.second.image);
  }

  drawGrid(painter, 16, QColor(0, 0, 0, 64));
  drawGrid(painter, 512, QColor(0, 0, 0, 160));
  drawStructures(painter);

  // The X and Z axes along the edges of the blocks at 0, crossing at the corner of the block 0 0
  painter.setPen(QColor(255, 0, 0));

  if (offset.x() >= 0 && offset.x() <= width())
    painter.drawLine(QLineF(std::round(offset.x()), 0, std::round(offset.x()),
                            height()));

  if (offset.y() >= 0 && offset.y() <= height())
    painter.drawLine(QLineF(0, std::round(offset.y()), width(),
                            std::round(offset.y())));

  drawSelection(painter);
  drawReadout(painter);
}

void TopDownView::drawGrid(QPainter &painter, int step, QColor color) const {
  const double spacing = step * zoom;

  if (spacing < GRID_SPACING)
    return;

  color.setAlphaF(color.alphaF() *
                  std::min(1.0, (spacing - GRID_SPACING) / (3 * GRID_SPACING)));
  painter.setPen(color);

  const QPointF from = toBlock(QPointF(0, 0)),
                to = toBlock(QPointF(width(), height()));

  for (double x = std::floor(from.x() / step) * step; x <= to.x(); x += step) {
    const double screen = std::round(toScreen(QPointF(x, 0)).x());
    painter.drawLine(QLineF(screen, 0, screen, height()));
  }

  for (double z = std::floor(from.y() / step) * step; z <= to.y(); z += step) {
    const double screen = std::round(toScreen(QPointF(0, z)).y());
    painter.drawLine(QLineF(0, screen, width(), screen));
  }
}

void TopDownView::addStructureKind(const std::string &id) {
  if (structureKinds.count(id))
    return;

  auto *action = new QAction(QString::fromStdString(id), structuresMenu);
  action->setCheckable(true);
  action->setChecked(!hiddenStructures.count(id));

  connect(action, &QAction::toggled, this, [this, id](bool checked) {
    if (checked)
      hiddenStructures.erase(id);
    else
      hiddenStructures.insert(id);

    update();
  });

  insertSorted(structuresMenu, structureKinds, id, action);
}

void TopDownView::addBiome(const std::string &id) {
  if (biomeKinds.count(id))
    return;

  auto *action = new QAction(QString::fromStdString(id), biomesMenu);
  action->setCheckable(true);
  action->setChecked(wantedBiomes.count(id));

  // Only the topmost biomes are kept when drawing, so the map is drawn again to look for others
  connect(action, &QAction::toggled, this, [this, id](bool checked) {
    if (checked)
      wantedBiomes.insert(id);
    else
      wantedBiomes.erase(id);

    scan();
  });

  insertSorted(biomesMenu, biomeKinds, id, action);
}

bool TopDownView::structuresShown() const { return zoom >= STRUCTURE_ZOOM; }

void TopDownView::drawStructures(QPainter &painter) const {
  if (!structuresShown())
    return;

  painter.setOpacity(
      std::min(1.0, (zoom - STRUCTURE_ZOOM) / (3 * STRUCTURE_ZOOM)));

  for (const auto &region : tiles)
    for (const mcmap::Structure &structure : region.second.map.structures) {
      if (hiddenStructures.count(structure.id))
        continue;

      // The pieces as a single shape, for the parts where they overlap to be filled once as in saved maps
      QPainterPath pieces;
      pieces.setFillRule(Qt::WindingFill);

      for (const mcmap::BoundingBox &piece : structure.pieces) {
        const QRectF target(toScreen(QPointF(piece.minX, piece.minZ)),
                            toScreen(QPointF(piece.maxX + 1, piece.maxZ + 1)));

        if (target.intersects(rect()))
          pieces.addRect(target);
      }

      if (pieces.isEmpty())
        continue;

      QColor color =
          QColor::fromHsv(mcmap::structureHue(structure.id), 255, 255);
      painter.setPen(color);
      color.setAlpha(48);
      painter.setBrush(color);
      painter.drawPath(pieces);
    }

  painter.setBrush(Qt::NoBrush);
  painter.setOpacity(1);
}

void TopDownView::drawSelection(QPainter &painter) const {
  if (selection.isUndefined())
    return;

  // Cropped to just past the view, as the selection can be far wider than the screen once zoomed in
  const QRectF target =
      QRectF(toScreen(QPointF(selection.minX, selection.minZ)),
             toScreen(QPointF(double(selection.maxX) + 1,
                              double(selection.maxZ) + 1)))
          .intersected(QRectF(rect()).adjusted(-1, -1, 1, 1));

  if (target.isEmpty())
    return;

  painter.setPen(Qt::white);
  painter.setBrush(QColor(255, 255, 255, 40));
  painter.drawRect(target);
  painter.setBrush(Qt::NoBrush);
}

void TopDownView::drawReadout(QPainter &painter) const {
  QStringList lines;

  if (loading)
    lines << QString("Drawing regions %1/%2").arg(regionsDone).arg(regionsTotal);

  if (cursor) {
    const QPoint block = blockAt(*cursor);
    const int32_t x = block.x(), z = block.y();

    // The Y of a biome looked for is shown where it was found, for the coordinates to read in order
    if (const std::optional<int16_t> y = foundAt(x, z))
      lines << QString("X %1  Y %2  Z %3  %4")
                   .arg(x)
                   .arg(*y)
                   .arg(z)
                   .arg(biomeAt(x, z));
    else
      lines << QString("X %1  Z %2  %3").arg(x).arg(z).arg(biomeAt(x, z));

    // Structures under the cursor are listed only while they are shown
    if (structuresShown())
      lines << structuresAt(x, z);
  }

  if (lines.empty())
    return;

  const QString text = lines.join('\n').trimmed();
  const int margin = 8, padding = 6;

  QRect box = painter.fontMetrics()
                  .boundingRect(rect(), Qt::AlignLeft, text)
                  .adjusted(-padding, -padding, padding, padding);
  box.moveBottomLeft(QPoint(margin, height() - margin));

  painter.fillRect(box, QColor(0, 0, 0, 160));
  painter.setPen(Qt::white);
  painter.drawText(box.adjusted(padding, padding, -padding, -padding),
                   Qt::AlignLeft, text);
}

QString TopDownView::biomeAt(int32_t x, int32_t z) const {
  const auto tile = tiles.find({REGION(CHUNK(x)), REGION(CHUNK(z))});

  return tile == tiles.end()
             ? QString()
             : QString::fromStdString(tile->second.map.biome(x, z));
}

std::optional<int16_t> TopDownView::foundAt(int32_t x, int32_t z) const {
  const auto tile = tiles.find({REGION(CHUNK(x)), REGION(CHUNK(z))});

  return tile == tiles.end() ? std::nullopt : tile->second.map.found(x, z);
}

QStringList TopDownView::structuresAt(int32_t x, int32_t z) const {
  QStringList ids;

  for (const auto &region : tiles)
    for (const mcmap::Structure &structure : region.second.map.structures)
      if (!hiddenStructures.count(structure.id) &&
          std::any_of(structure.pieces.begin(), structure.pieces.end(),
                      [&](const mcmap::BoundingBox &piece) {
                        return piece.overlaps_column(x, z);
                      }))
        ids << QString::fromStdString(structure.id);

  return ids;
}

#include "topdownview.moc"
