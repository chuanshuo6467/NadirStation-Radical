// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The chain, drawn and wired.
//
// A pipeline document is a graph, and a graph is the one form in which "what feeds what" is visible.
// This tool opens a document and draws it -- a box per node with the kinds it declares, a wire per
// hand-off, a dashed red wire and a kind label where the kinds do not meet, a grey box naming the
// stage when no plugin provides it -- and it edits it, because an editor that cannot add a wire is a
// diagram.
//
//   NadirStation_ChainGraph                        list the pipelines it can find
//   NadirStation_ChainGraph <document.json>        draw and edit it
//   NadirStation_ChainGraph <document.json> --png out.png    draw it without a window, for a test
//
// Editing: drag a box to move it, drag from the right-hand pin to another box's left-hand pin to wire
// them, right-click or Delete removes the selected box and its wires, Ctrl+N adds a stage, Ctrl+S
// saves.
//
// Saving writes the graph form. A list document is upgraded on save -- the conversion is the one the
// runner does when it reads a list, so nothing about how the chain runs changes, only how it is
// written down. The layout still goes to a sidecar (`<document>.layout.json`), because where a box
// sits is the operator's business and the runner has no opinion about x and y.

#include <nadir/core/Graph.h>
#include <nadir/core/PluginRegistry.h>

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QStringList>
#include <QWidget>
#include <algorithm>
#include <cstdio>

namespace {

constexpr int kNodeWidth = 210;
constexpr int kNodeHeight = 78;
constexpr int kColumnGap = 90;
constexpr int kRowGap = 34;
constexpr int kTop = 96;
constexpr qreal kPinRadius = 5.0;
constexpr qreal kPinGrab = 11.0;

// What the canvas needs to know about a node: how to draw it, and where its pins are. The document
// is kept beside this rather than in it, so an edit here is an edit to the document's x/y and to its
// wires and nothing else.
struct NodeVisual {
    QString stage;
    QString name;
    QString accepts;
    QString produces;
    bool missing = false;
    int inputPins = 1;      // how many left-hand pins to draw
    QPointF position;
};

class Canvas : public QWidget {
public:
    explicit Canvas(QString document) : document_(std::move(document)) { load(); }

    bool failed() const { return failed_; }
    int stageCount() const { return int(nodes_.size()); }

    // A wire whose ends declare different kinds. Counted from the document's wires rather than from
    // adjacency, which is the difference between a drawing of a graph and a drawing of a list.
    int brokenWires() const {
        int broken = 0;
        for (const auto& wire : graph_.wires) {
            const int fromIndex = indexOf(wire.from);
            const int toIndex = indexOf(wire.to);
            if (fromIndex < 0 || toIndex < 0) continue;
            const auto& from = nodes_[size_t(fromIndex)];
            const auto& to = nodes_[size_t(toIndex)];
            if (from.missing || to.missing) continue;
            // blocks.sync takes whatever arrives, so nothing can be wrong with its input.
            if (to.accepts == QLatin1String("none")) continue;
            if (from.produces != to.accepts) ++broken;
        }
        return broken;
    }

    int missingStages() const {
        int missing = 0;
        for (const auto& node : nodes_) if (node.missing) ++missing;
        return missing;
    }

    QString layoutPath() const { return nadir::GraphDocument::layoutPathFor(document_); }

    // Writes the document, graph form, and the layout beside it. Both, because a save that kept only
    // one of them would either lose where the boxes are or lose what they are wired to.
    bool save() {
        for (int i = 0; i < int(nodes_.size()); ++i) {
            graph_.nodes[size_t(i)].x = nodes_[size_t(i)].position.x();
            graph_.nodes[size_t(i)].y = nodes_[size_t(i)].position.y();
            graph_.nodes[size_t(i)].placed = true;
        }
        QJsonObject positions;
        for (const auto& node : graph_.nodes)
            positions.insert(node.id, QJsonArray{node.x, node.y});
        if (QFile layout(layoutPath()); layout.open(QIODevice::WriteOnly))
            layout.write(QJsonDocument(positions).toJson(QJsonDocument::Indented));

        QFile file(document_);
        if (!file.open(QIODevice::WriteOnly)) return false;
        file.write(QJsonDocument(graph_.toJson()).toJson(QJsonDocument::Indented));
        graph_.wasLinear = false;
        dirty_ = false;
        return true;
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.fillRect(rect(), palette().color(QPalette::Base));

        QFont title = font();
        title.setPointSizeF(font().pointSizeF() + 0.5);
        QFont small = font();
        small.setPointSizeF(font().pointSizeF() - 1.0);

        painter.setPen(palette().color(QPalette::Text));
        painter.setFont(title);
        painter.drawText(24, 30, QStringLiteral("%1%2").arg(QFileInfo(document_).fileName(),
                                                           dirty_ ? QStringLiteral(" *") : QString()));
        painter.setFont(small);
        painter.setPen(palette().color(QPalette::Mid));
        painter.drawText(24, 52,
                         QStringLiteral("%1 node(s) · %2 wire(s) · %3 · %4")
                             .arg(nodes_.size())
                             .arg(graph_.wires.size())
                             .arg(missingStages() == 0 ? QStringLiteral("all plugins present")
                                                       : QStringLiteral("%1 missing").arg(missingStages()))
                             .arg(brokenWires() == 0 ? QStringLiteral("kinds line up")
                                                     : QStringLiteral("%1 wire(s) with mismatched kinds")
                                                           .arg(brokenWires())));

        // Wires first, so a box covers the end of its own wire.
        for (const auto& wire : graph_.wires) {
            const int fromIndex = indexOf(wire.from);
            const int toIndex = indexOf(wire.to);
            if (fromIndex < 0 || toIndex < 0) continue;
            const auto& from = nodes_[size_t(fromIndex)];
            const auto& to = nodes_[size_t(toIndex)];
            const QPointF start = pinRight(from.position);
            const QPointF end = pinLeft(to.position, wire.toPort, to.inputPins);

            const bool matches = from.missing || to.missing || to.accepts == QLatin1String("none")
                                 || from.produces == to.accepts;

            QPainterPath path(start);
            const qreal bend = std::max<qreal>(40.0, std::abs(end.x() - start.x()) * 0.45);
            path.cubicTo(start + QPointF(bend, 0), end - QPointF(bend, 0), end);

            QPen pen(matches ? palette().color(QPalette::Mid) : QColor(200, 60, 60));
            pen.setWidthF(matches ? 1.5 : 2.0);
            if (!matches) pen.setStyle(Qt::DashLine);
            painter.setPen(pen);
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(path);

            if (!matches) {
                painter.setFont(small);
                painter.setPen(QColor(200, 60, 60));
                painter.drawText(QPointF((start.x() + end.x()) / 2 - 60, (start.y() + end.y()) / 2 - 8),
                                 QStringLiteral("%1 -> %2").arg(from.produces, to.accepts));
            }
        }

        // The wire being dragged, so the gesture has feedback before it lands.
        if (wiring_ >= 0) {
            QPen pen(palette().color(QPalette::Highlight));
            pen.setWidthF(2.0);
            pen.setStyle(Qt::DashLine);
            painter.setPen(pen);
            painter.drawLine(pinRight(nodes_[size_t(wiring_)].position), cursor_);
        }

        for (int i = 0; i < int(nodes_.size()); ++i) {
            const auto& node = nodes_[size_t(i)];
            const QRectF box(node.position, QSizeF(kNodeWidth, kNodeHeight));
            const bool selected = i == selected_;
            QPen border(node.missing ? QColor(150, 150, 150) : palette().color(QPalette::Mid), 1.0);
            if (selected) {
                border.setColor(palette().color(QPalette::Highlight));
                border.setWidthF(2.0);
            }
            painter.setPen(border);
            painter.setBrush(node.missing ? palette().color(QPalette::Window)
                                          : palette().color(QPalette::AlternateBase));
            painter.drawRoundedRect(box, 8, 8);

            painter.setPen(node.missing ? palette().color(QPalette::Mid) : palette().color(QPalette::Text));
            painter.setFont(title);
            painter.drawText(box.adjusted(14, 10, -14, 0), Qt::AlignLeft | Qt::AlignTop,
                             node.missing ? QStringLiteral("missing: %1").arg(node.stage) : node.name);

            painter.setFont(small);
            painter.setPen(palette().color(QPalette::Mid));
            painter.drawText(box.adjusted(14, 34, -14, 0), Qt::AlignLeft | Qt::AlignTop,
                             QStringLiteral("%1  ->  %2").arg(node.accepts, node.produces));
            painter.drawText(box.adjusted(14, 52, -14, 0), Qt::AlignLeft | Qt::AlignTop,
                             graph_.nodes[size_t(i)].id);

            painter.setPen(Qt::NoPen);
            painter.setBrush(palette().color(QPalette::Highlight));
            painter.drawEllipse(pinRight(node.position), kPinRadius, kPinRadius);
            painter.setBrush(palette().color(QPalette::Mid));
            for (int port = 0; port < node.inputPins; ++port)
                painter.drawEllipse(pinLeft(node.position, port, node.inputPins), kPinRadius, kPinRadius);
        }
    }

    void mousePressEvent(QMouseEvent* event) override {
        const QPointF at = event->position();

        if (event->button() == Qt::RightButton) {
            // Right-click removes: a node and every wire to it. Deleting a wire on its own needs a
            // hit test against a curve, which is a worse gesture than deleting and re-drawing.
            const int hit = nodeAt(at);
            if (hit >= 0) {
                removeNode(hit);
                update();
            }
            return;
        }

        // A drag from an output pin starts a wire. Checked before the box, because the pin sits on
        // the box's edge and is the smaller target.
        for (int i = 0; i < int(nodes_.size()); ++i) {
            if (QLineF(at, pinRight(nodes_[size_t(i)].position)).length() <= kPinGrab) {
                wiring_ = i;
                cursor_ = at;
                update();
                return;
            }
        }

        const int hit = nodeAt(at);
        selected_ = hit;
        if (hit >= 0) {
            dragged_ = hit;
            grabOffset_ = at - nodes_[size_t(hit)].position;
        }
        update();
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        cursor_ = event->position();
        if (wiring_ >= 0) {
            update();
            return;
        }
        if (dragged_ < 0) return;
        nodes_[size_t(dragged_)].position = cursor_ - grabOffset_;
        dirty_ = true;
        update();
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (wiring_ >= 0) {
            const int target = inputPinAt(event->position());
            if (target >= 0 && target != wiring_) connectNodes(wiring_, target);
            wiring_ = -1;
            update();
            return;
        }
        if (dragged_ >= 0) {
            save();
            dragged_ = -1;
            update();
        }
    }

    void keyPressEvent(QKeyEvent* event) override {
        const bool control = event->modifiers() & Qt::ControlModifier;
        if (control && event->key() == Qt::Key_S) {
            save();
            update();
            return;
        }
        if (control && event->key() == Qt::Key_N) {
            addNode();
            return;
        }
        if (event->key() == Qt::Key_Delete && selected_ >= 0) {
            removeNode(selected_);
            selected_ = -1;
            update();
            return;
        }
        QWidget::keyPressEvent(event);
    }

private:
    static QPointF pinLeft(const QPointF& position, int port, int ports) {
        if (ports <= 1) return position + QPointF(0, kNodeHeight / 2.0);
        // Spread the input pins down the left edge, so a join is visible as one.
        const qreal step = kNodeHeight / qreal(ports + 1);
        return position + QPointF(0, step * qreal(port + 1));
    }
    static QPointF pinRight(const QPointF& position) {
        return position + QPointF(kNodeWidth, kNodeHeight / 2.0);
    }

    int indexOf(const QString& id) const {
        for (int i = 0; i < int(graph_.nodes.size()); ++i)
            if (graph_.nodes[size_t(i)].id == id) return i;
        return -1;
    }

    int nodeAt(const QPointF& at) const {
        for (int i = int(nodes_.size()) - 1; i >= 0; --i) {
            const QRectF box(nodes_[size_t(i)].position, QSizeF(kNodeWidth, kNodeHeight));
            if (box.contains(at)) return i;
        }
        return -1;
    }

    int inputPinAt(const QPointF& at) const {
        for (int i = 0; i < int(nodes_.size()); ++i) {
            for (int port = 0; port < nodes_[size_t(i)].inputPins; ++port) {
                if (QLineF(at, pinLeft(nodes_[size_t(i)].position, port, nodes_[size_t(i)].inputPins)).length()
                    <= kPinGrab)
                    return i;
            }
        }
        return -1;
    }

    void connectNodes(int fromIndex, int toIndex) {
        const auto& from = graph_.nodes[size_t(fromIndex)];
        const auto& to = graph_.nodes[size_t(toIndex)];
        for (const auto& wire : graph_.wires)
            if (wire.from == from.id && wire.to == to.id) return;   // already there

        // The port a new input takes is the next free one, which is what makes a join's order the
        // order the wires were drawn rather than a number the user has to type.
        int port = 0;
        for (const auto& wire : graph_.wires)
            if (wire.to == to.id) port = std::max(port, wire.toPort + 1);

        graph_.wires.append(nadir::GraphWire{from.id, to.id, 0, port});
        refreshPins();
        dirty_ = true;
        save();
        update();
    }

    void removeNode(int index) {
        const auto id = graph_.nodes[size_t(index)].id;
        QVector<nadir::GraphWire> kept;
        for (const auto& wire : graph_.wires)
            if (wire.from != id && wire.to != id) kept.append(wire);
        graph_.wires = kept;
        graph_.nodes.remove(index);
        nodes_.erase(nodes_.begin() + index);
        selected_ = -1;
        refreshPins();
        dirty_ = true;
        save();
        update();
    }

    void addNode() {
        auto& registry = nadir::PluginRegistry::instance();
        QStringList ids;
        for (const auto& info : registry.stages()) ids << info.id;
        if (ids.isEmpty()) return;
        ids.sort();

        bool accepted = false;
        const auto chosen = QInputDialog::getItem(this, QStringLiteral("Add a stage"),
                                                  QStringLiteral("Stage to add:"), ids, 0, false, &accepted);
        if (!accepted || chosen.isEmpty()) return;

        // A fresh id: the stage name, or the stage name and a number when it is already used.
        QString id = chosen;
        int suffix = 2;
        while (indexOf(id) >= 0) id = QStringLiteral("%1#%2").arg(chosen).arg(suffix++);

        nadir::GraphNode node;
        node.id = id;
        node.stage = chosen;
        node.x = 40.0;
        node.y = kTop + double(nodes_.size()) * (kNodeHeight + kRowGap);
        node.placed = true;
        graph_.nodes.append(node);

        nodes_.push_back(visualFor(graph_.nodes.last()));
        nodes_.back().position = QPointF(node.x, node.y);
        dirty_ = true;
        save();
        // A new node has to be wired to be part of the chain; saying so is cheaper than a document
        // that configures and then reports "two nodes take no input".
        std::printf("%s added. Drag from another node's right-hand pin onto its left-hand pin to wire it.\n",
                    qPrintable(id));
        update();
    }

    NodeVisual visualFor(const nadir::GraphNode& node) const {
        auto& registry = nadir::PluginRegistry::instance();
        const auto info = registry.stageInfo(node.stage);
        NodeVisual visual;
        visual.stage = node.stage;
        visual.missing = info.id.isEmpty();
        visual.name = visual.missing ? node.stage : info.name;
        visual.accepts =
            visual.missing ? QStringLiteral("?") : QString::fromLatin1(nadir::sdk::kindName(info.accepts));
        visual.produces =
            visual.missing ? QStringLiteral("?") : QString::fromLatin1(nadir::sdk::kindName(info.produces));
        visual.position = QPointF(node.x, node.y);
        return visual;
    }

    void refreshPins() {
        for (int i = 0; i < int(nodes_.size()); ++i) {
            int highest = 0;
            for (const auto& wire : graph_.wires)
                if (wire.to == graph_.nodes[size_t(i)].id) highest = std::max(highest, wire.toPort + 1);
            nodes_[size_t(i)].inputPins = std::max(1, highest);
        }
    }

    void load() {
        auto& registry = nadir::PluginRegistry::instance();
        registry.scan();

        QString error;
        auto graph = nadir::GraphDocument::fromFile(document_, &error);
        if (!graph) {
            std::printf("%s\n", qPrintable(error));
            failed_ = true;
            return;
        }
        graph_ = std::move(*graph);

        // A sidecar layout wins over whatever the document says, because it is the more recent of the
        // two -- a drag writes only the sidecar until the document is saved.
        QJsonObject positions;
        if (QFile layout(layoutPath()); layout.open(QIODevice::ReadOnly))
            positions = QJsonDocument::fromJson(layout.readAll()).object();

        bool complete = !positions.isEmpty();
        for (const auto& node : graph_.nodes) {
            auto visual = visualFor(node);
            if (positions.contains(node.id)) {
                const auto at = positions.value(node.id).toArray();
                if (at.size() == 2) visual.position = QPointF(at.at(0).toDouble(), at.at(1).toDouble());
            } else {
                complete = false;
            }
            nodes_.push_back(visual);
        }
        // A sidecar that covers only some of the nodes would leave the rest stacked at the origin, so
        // it is used only when it covers all of them.
        if (!complete) layoutByDepth(&nodes_);
        refreshPins();

        int widest = 0, lowest = 0;
        for (const auto& node : nodes_) {
            widest = std::max(widest, int(node.position.x()) + kNodeWidth + 40);
            lowest = std::max(lowest, int(node.position.y()) + kNodeHeight + 40);
        }
        resize(std::max(900, widest), std::max(300, lowest));
    }

    // Left to right by distance from the entry, which is the only arrangement that makes a chain read
    // as a chain without dragging every box first.
    void layoutByDepth(std::vector<NodeVisual>* nodes) {
        const auto count = int(graph_.nodes.size());
        QVector<int> depth(count, 0);
        // The document is acyclic -- fromJson refuses a self-wire, the runner refuses a loop -- so a
        // bounded relaxation is enough and cannot spin.
        for (int pass = 0; pass < count; ++pass) {
            bool changed = false;
            for (const auto& wire : graph_.wires) {
                const int from = indexOf(wire.from);
                const int to = indexOf(wire.to);
                if (from < 0 || to < 0) continue;
                if (depth[to] < depth[from] + 1) {
                    depth[to] = depth[from] + 1;
                    changed = true;
                }
            }
            if (!changed) break;
        }
        QVector<int> perColumn(count + 1, 0);
        for (int i = 0; i < count; ++i) {
            const int column = depth[i];
            const int row = perColumn[column]++;
            (*nodes)[size_t(i)].position =
                QPointF(24.0 + column * (kNodeWidth + kColumnGap), kTop + row * (kNodeHeight + kRowGap));
        }
    }

    QString document_;
    nadir::GraphDocument graph_;
    std::vector<NodeVisual> nodes_;
    int dragged_ = -1;
    int wiring_ = -1;
    int selected_ = -1;
    QPointF grabOffset_;
    QPointF cursor_;
    bool dirty_ = false;
    bool failed_ = false;
};

// Where the pipelines live beside the executable, so running it with no argument is useful too.
QStringList pipelineDocuments() {
    const QDir base(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("pipelines")));
    QStringList files;
    for (const auto& name : base.entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name)) {
        if (name.endsWith(QLatin1String(".layout.json"))) continue;   // a sidecar is not a document
        files << base.filePath(name);
    }
    return files;
}

}  // namespace

int main(int argc, char** argv) {
#ifdef Q_OS_WIN
    // --png renders with the offscreen platform, which has no font database of its own: without a font
    // directory every label comes out as a row of empty boxes. Set before QApplication exists, because
    // that is when the platform plugin reads it.
    if (qEnvironmentVariableIsEmpty("QT_QPA_FONTDIR")) {
        const auto windir = qEnvironmentVariable("WINDIR", QStringLiteral("C:/Windows"));
        qputenv("QT_QPA_FONTDIR", (windir + QStringLiteral("/Fonts")).toLocal8Bit());
    }
#endif
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("NADIR_Station_ChainGraph"));

    QString document;
    QString png;
    for (int i = 1; i < argc; ++i) {
        const QString argument = QString::fromLocal8Bit(argv[i]);
        if (argument == QLatin1String("--png") && i + 1 < argc) {
            png = QString::fromLocal8Bit(argv[++i]);
        } else if (!argument.startsWith(QLatin1Char('-'))) {
            document = argument;
        }
    }

    if (document.isEmpty()) {
        const auto files = pipelineDocuments();
        if (files.isEmpty()) {
            std::printf("no pipelines found beside the executable\n");
            return 1;
        }
        for (const auto& file : files) std::printf("%s\n", qPrintable(file));
        std::printf("\npass one of the above to draw it\n");
        return 0;
    }

    Canvas canvas(document);
    if (canvas.failed()) return 2;

    if (!png.isEmpty()) {
        // The headless form exists so a test can check that a document draws at all, and so a picture
        // can be attached to a bug report without anyone opening a window.
        // Shown and polished before the grab: an offscreen platform that has never shown the widget
        // paints with an unpolished font engine, which looks like a broken font rather than a
        // missing call.
        canvas.show();
        QCoreApplication::processEvents();
        canvas.grab().save(png);
        canvas.hide();
        std::printf("%s: %d node(s), %d missing, %d wire(s) with mismatched kinds -> %s\n",
                    qPrintable(QFileInfo(document).fileName()), canvas.stageCount(), canvas.missingStages(),
                    canvas.brokenWires(), qPrintable(png));
        return canvas.brokenWires() == 0 && canvas.missingStages() == 0 ? 0 : 2;
    }

    canvas.setWindowTitle(QStringLiteral("Chain — %1").arg(QFileInfo(document).fileName()));
    canvas.resize(1200, 440);
    canvas.show();
    return app.exec();
}
