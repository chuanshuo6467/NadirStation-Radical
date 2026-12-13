// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The chain, drawn.
//
// A pipeline document is a list of stages, and a list is a poor way to see a chain: what a reader wants
// is which stage feeds which, where the data changes kind, and which one is missing. This tool opens a
// document and draws it -- boxes with their declared input and output, wires between them, a wire drawn
// red where the kinds do not meet, and a grey box where a plugin is not installed.
//
// The layout is a sidecar (`<document>.layout.json`) rather than a field in the document, so dragging a
// box cannot change what the runner reads. That is the whole difference between a drawing and a
// document, and it is worth keeping while the runner has no idea what x and y are.
//
//   NadirStation_ChainGraph                      list the pipelines it can find
//   NadirStation_ChainGraph <pipeline.json>      draw that one
//   NadirStation_ChainGraph <pipeline.json> --png out.png    draw it without a window, for a test

#include <nadir/core/PluginRegistry.h>

#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QWidget>
#include <cstdio>

namespace {

constexpr int kNodeWidth = 200;
constexpr int kNodeHeight = 76;
constexpr int kColumnGap = 90;
constexpr int kTop = 96;

struct Node {
    QString id;              // "fir.rrc"
    QString name;            // as the plugin declared it
    QString accepts;         // "Iq"
    QString produces;        // "Iq"
    bool missing = false;    // no plugin provides it
    QPointF position;
};

class Canvas : public QWidget {
public:
    explicit Canvas(QString document) : document_(std::move(document)) { load(); }

    // Saved beside the document, never inside it: the chain is what the runner reads, the layout is
    // what the operator arranged.
    QString layoutPath() const {
        const QFileInfo info(document_);
        return info.absolutePath() + QLatin1Char('/') + info.completeBaseName() + QStringLiteral(".layout.json");
    }

    int stageCount() const { return static_cast<int>(nodes_.size()); }

    int brokenWires() const {
        int broken = 0;
        for (std::size_t i = 0; i + 1 < nodes_.size(); ++i)
            if (nodes_[i].produces != nodes_[i + 1].accepts) ++broken;
        return broken;
    }
    int missingStages() const {
        int missing = 0;
        for (const auto& node : nodes_) if (node.missing) ++missing;
        return missing;
    }

    void saveLayout() {
        QJsonObject positions;
        for (const auto& node : nodes_)
            positions.insert(node.id, QJsonArray{node.position.x(), node.position.y()});
        QFile file(layoutPath());
        if (!file.open(QIODevice::WriteOnly)) return;
        file.write(QJsonDocument(positions).toJson(QJsonDocument::Indented));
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
        painter.drawText(24, 34, QFileInfo(document_).fileName());
        painter.setFont(small);
        painter.setPen(palette().color(QPalette::Mid));
        painter.drawText(24, 56,
                         QStringLiteral("%1 stage(s) · %2 · %3")
                             .arg(nodes_.size())
                             .arg(missingStages() == 0 ? QStringLiteral("all plugins present")
                                                       : QStringLiteral("%1 missing").arg(missingStages()))
                             .arg(brokenWires() == 0 ? QStringLiteral("kinds line up")
                                                     : QStringLiteral("%1 wire(s) with mismatched kinds")
                                                           .arg(brokenWires())));

        // Wires first, so a box covers the end of its own wire.
        for (std::size_t i = 0; i + 1 < nodes_.size(); ++i) {
            const auto& from = nodes_[i];
            const auto& to = nodes_[i + 1];
            const QPointF start = pinRight(from.position);
            const QPointF end = pinLeft(to.position);
            const bool matches = from.produces == to.accepts;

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
                painter.drawText(QPointF((start.x() + end.x()) / 2 - 70, start.y() - 8),
                                 QStringLiteral("%1 -> %2").arg(from.produces, to.accepts));
            }
        }

        for (const auto& node : nodes_) {
            const QRectF box(node.position, QSizeF(kNodeWidth, kNodeHeight));
            painter.setPen(QPen(node.missing ? QColor(150, 150, 150) : palette().color(QPalette::Mid), 1.0));
            painter.setBrush(node.missing ? palette().color(QPalette::Window)
                                          : palette().color(QPalette::AlternateBase));
            painter.drawRoundedRect(box, 8, 8);

            painter.setPen(node.missing ? palette().color(QPalette::Mid) : palette().color(QPalette::Text));
            painter.setFont(title);
            painter.drawText(box.adjusted(14, 12, -14, 0), Qt::AlignLeft | Qt::AlignTop,
                             node.missing ? QStringLiteral("missing: %1").arg(node.id) : node.name);

            painter.setFont(small);
            painter.setPen(palette().color(QPalette::Mid));
            painter.drawText(box.adjusted(14, 38, -14, 0), Qt::AlignLeft | Qt::AlignTop,
                             QStringLiteral("%1  ->  %2").arg(node.accepts, node.produces));
            painter.drawText(box.adjusted(14, 56, -14, 0), Qt::AlignLeft | Qt::AlignTop, node.id);

            // Pins: the two ends a wire attaches to, drawn so the eye can follow them.
            painter.setPen(Qt::NoPen);
            painter.setBrush(palette().color(QPalette::Mid));
            painter.drawEllipse(pinLeft(node.position), 4.0, 4.0);
            painter.drawEllipse(pinRight(node.position), 4.0, 4.0);
        }
    }

    void mousePressEvent(QMouseEvent* event) override {
        dragged_ = -1;
        for (std::size_t i = 0; i < nodes_.size(); ++i) {
            const QRectF box(nodes_[i].position, QSizeF(kNodeWidth, kNodeHeight));
            if (box.contains(event->position())) {
                dragged_ = static_cast<int>(i);
                grabOffset_ = event->position() - nodes_[i].position;
                break;
            }
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (dragged_ < 0) return;
        nodes_[static_cast<std::size_t>(dragged_)].position = event->position() - grabOffset_;
        update();
    }

    void mouseReleaseEvent(QMouseEvent*) override {
        if (dragged_ >= 0) saveLayout();
        dragged_ = -1;
    }

private:
    static QPointF pinLeft(const QPointF& position) { return position + QPointF(0, kNodeHeight / 2.0); }
    static QPointF pinRight(const QPointF& position) { return position + QPointF(kNodeWidth, kNodeHeight / 2.0); }

    void load() {
        auto& registry = nadir::PluginRegistry::instance();
        registry.scan();

        QFile file(document_);
        if (!file.open(QIODevice::ReadOnly)) {
            std::printf("cannot open %s\n", qPrintable(document_));
            return;
        }
        const auto document = QJsonDocument::fromJson(file.readAll()).object();

        QJsonObject positions;
        if (QFile layout(layoutPath()); layout.open(QIODevice::ReadOnly))
            positions = QJsonDocument::fromJson(layout.readAll()).object();

        const auto stages = document.value(QStringLiteral("stages")).toArray();
        int column = 0;
        for (const auto& entry : stages) {
            const auto object = entry.toObject();
            Node node;
            node.id = object.value(QStringLiteral("id")).toString();
            const auto info = registry.stageInfo(node.id);
            node.missing = info.id.isEmpty();
            node.name = node.missing ? node.id : info.name;
            node.accepts = node.missing ? QStringLiteral("?") : QString::fromLatin1(nadir::sdk::kindName(info.accepts));
            node.produces = node.missing ? QStringLiteral("?") : QString::fromLatin1(nadir::sdk::kindName(info.produces));
            node.position = positions.contains(node.id)
                                ? QPointF(positions.value(node.id).toArray().at(0).toDouble(),
                                          positions.value(node.id).toArray().at(1).toDouble())
                                : QPointF(24.0 + column * (kNodeWidth + kColumnGap), kTop);
            nodes_.push_back(node);
            ++column;
        }
        resize(std::max(900, 72 + column * (kNodeWidth + kColumnGap)), 300);
    }

    QString document_;
    std::vector<Node> nodes_;
    int dragged_ = -1;
    QPointF grabOffset_;
};

// Where the pipelines live beside the executable, so running it with no argument is useful too.
QStringList pipelineDocuments() {
    const QDir base(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("pipelines")));
    QStringList files = base.entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name);
    for (auto& name : files) name = base.filePath(name);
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
        std::printf("%s: %d stage(s), %d missing, %d wire(s) with mismatched kinds -> %s\n",
                    qPrintable(QFileInfo(document).fileName()), canvas.stageCount(), canvas.missingStages(),
                    canvas.brokenWires(), qPrintable(png));
        return canvas.brokenWires() == 0 && canvas.missingStages() == 0 ? 0 : 2;
    }

    canvas.setWindowTitle(QStringLiteral("Chain — %1").arg(QFileInfo(document).fileName()));
    canvas.resize(1200, 420);
    canvas.show();
    return app.exec();
}
