// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#include <nadir/core/Graph.h>

#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QSet>

namespace nadir {

namespace {

QString nodeIdFor(const QString& stage, int index, const QSet<QString>& seen) {
    // A stage that appears once keeps its own name, because "fir.rrc -> costas.bpsk" reads as the
    // chain does. A repeated one is numbered, because two nodes cannot share an id and a document
    // with two slicers is exactly the case a graph exists for.
    if (!seen.contains(stage)) return stage;
    return QStringLiteral("%1#%2").arg(stage).arg(index);
}

}  // namespace

const GraphNode* GraphDocument::node(const QString& id) const {
    for (const auto& n : nodes)
        if (n.id == id) return &n;
    return nullptr;
}

GraphNode* GraphDocument::node(const QString& id) {
    for (auto& n : nodes)
        if (n.id == id) return &n;
    return nullptr;
}

QVector<GraphWire> GraphDocument::wiresInto(const QString& nodeId) const {
    QVector<GraphWire> out;
    for (const auto& wire : wires)
        if (wire.to == nodeId) out.append(wire);
    return out;
}

QVector<GraphWire> GraphDocument::wiresOutOf(const QString& nodeId) const {
    QVector<GraphWire> out;
    for (const auto& wire : wires)
        if (wire.from == nodeId) out.append(wire);
    return out;
}

QStringList GraphDocument::sources() const {
    QStringList out;
    for (const auto& n : nodes)
        if (wiresInto(n.id).isEmpty()) out.append(n.id);
    return out;
}

QString GraphDocument::layoutPathFor(const QString& documentPath) {
    const QFileInfo info(documentPath);
    return info.absolutePath() + QLatin1Char('/') + info.completeBaseName() + QStringLiteral(".layout.json");
}

std::optional<GraphDocument> GraphDocument::fromJson(const QByteArray& json, const QString& origin,
                                                     QString* error) {
    QJsonParseError parseError{};
    const auto doc = QJsonDocument::fromJson(json, &parseError);
    if (!doc.isObject()) {
        if (error) *error = QStringLiteral("%1: %2").arg(origin, parseError.errorString());
        return std::nullopt;
    }
    const auto root = doc.object();

    GraphDocument graph;
    graph.id = root.value(QStringLiteral("id")).toString();
    graph.name = root.value(QStringLiteral("name")).toString(graph.id);
    graph.note = root.value(QStringLiteral("note")).toString();
    if (graph.id.isEmpty()) {
        if (error) *error = QStringLiteral("%1: no id").arg(origin);
        return std::nullopt;
    }
    // The shape of the document. A document from a future version is refused rather than half-read,
    // because half a chain that runs is worse than a chain that says it cannot be read.
    const int version = root.value(QStringLiteral("version")).toInt(1);
    if (version > kGraphVersion) {
        if (error)
            *error = QStringLiteral("%1: document version %2, this build reads %3 -- it was written by a "
                                    "newer NADIR Station")
                         .arg(origin).arg(version).arg(kGraphVersion);
        return std::nullopt;
    }

    const auto match = root.value(QStringLiteral("match")).toObject();
    graph.matchSatellite = match.value(QStringLiteral("satellite")).toString();
    graph.matchSymbolRate = match.value(QStringLiteral("symbolRate")).toDouble(0.0);

    // Run properties. Kept at the top level rather than under a "run" object because both are one
    // number and a document that states them should read as plainly as it writes them.
    graph.threads = qMax(0, root.value(QStringLiteral("threads")).toInt(0));
    graph.edgeDepth = qMax(1, root.value(QStringLiteral("edgeDepth")).toInt(2));

    const auto nodesValue = root.value(QStringLiteral("nodes"));
    const auto stagesValue = root.value(QStringLiteral("stages"));
    if (nodesValue.isArray() && !nodesValue.toArray().isEmpty()) {
        QSet<QString> seen;
        for (const auto& value : nodesValue.toArray()) {
            const auto object = value.toObject();
            GraphNode node;
            node.id = object.value(QStringLiteral("id")).toString();
            node.stage = object.value(QStringLiteral("stage")).toString();
            if (node.stage.isEmpty()) node.stage = node.id;   // "id only" is the common case
            node.params = object.value(QStringLiteral("params")).toObject();
            // x/y at the top level, or nested under "at": [x, y]. Both are read, because a document
            // written by hand should not have to match the canvas's taste.
            if (object.contains(QStringLiteral("x")) && object.contains(QStringLiteral("y"))) {
                node.x = object.value(QStringLiteral("x")).toDouble();
                node.y = object.value(QStringLiteral("y")).toDouble();
                node.placed = true;
            } else if (const auto at = object.value(QStringLiteral("at")).toArray(); at.size() == 2) {
                node.x = at.at(0).toDouble();
                node.y = at.at(1).toDouble();
                node.placed = true;
            }
            if (node.id.isEmpty()) {
                if (error) *error = QStringLiteral("%1: a node has no id").arg(origin);
                return std::nullopt;
            }
            if (seen.contains(node.id)) {
                if (error) *error = QStringLiteral("%1: two nodes are both called %2").arg(origin, node.id);
                return std::nullopt;
            }
            seen.insert(node.id);
            graph.nodes.append(node);
        }

        // `wires` is what this writes; `edges` is accepted because the first draft of the format in
        // docs/GRAPH.md used that word and a document that already exists should keep working.
        const auto wiresValue = root.contains(QStringLiteral("wires"))
                                    ? root.value(QStringLiteral("wires")).toArray()
                                    : root.value(QStringLiteral("edges")).toArray();
        for (const auto& value : wiresValue) {
            const auto object = value.toObject();
            GraphWire wire;
            wire.from = object.value(QStringLiteral("from")).toString();
            wire.to = object.value(QStringLiteral("to")).toString();
            wire.fromPort = object.value(QStringLiteral("fromPort")).toInt(0);
            wire.toPort = object.value(QStringLiteral("toPort")).toInt(0);
            if (wire.from.isEmpty() || wire.to.isEmpty()) {
                if (error) *error = QStringLiteral("%1: a wire has no from or no to").arg(origin);
                return std::nullopt;
            }
            if (wire.from == wire.to) {
                if (error)
                    *error = QStringLiteral("%1: %2 is wired to itself; a feedback loop belongs inside a "
                                            "stage, not between two")
                                 .arg(origin, wire.from);
                return std::nullopt;
            }
            // Both ends have to exist before a wire means anything. A typo in one end is the most
            // common way a hand-written document fails, and saying which end is the whole value of
            // checking here rather than when the samples arrive.
            if (!graph.node(wire.from)) {
                if (error) *error = QStringLiteral("%1: wire from %2, which is not a node").arg(origin, wire.from);
                return std::nullopt;
            }
            if (!graph.node(wire.to)) {
                if (error) *error = QStringLiteral("%1: wire to %2, which is not a node").arg(origin, wire.to);
                return std::nullopt;
            }
            graph.wires.append(wire);
        }

        if (graph.wires.isEmpty() && graph.nodes.size() > 1) {
            if (error)
                *error = QStringLiteral("%1: %2 nodes and no wires -- a graph has to say what feeds what")
                             .arg(origin).arg(graph.nodes.size());
            return std::nullopt;
        }
        return graph;
    }

    if (!stagesValue.isArray() || stagesValue.toArray().isEmpty()) {
        if (error) *error = QStringLiteral("%1: no nodes and no stages").arg(origin);
        return std::nullopt;
    }

    // The list form, converted. Order is the only connection a list has, so it becomes a path.
    graph.wasLinear = true;
    QSet<QString> seen;
    const auto stages = stagesValue.toArray();
    for (int i = 0; i < stages.size(); ++i) {
        const auto object = stages.at(i).toObject();
        GraphNode node;
        node.stage = object.value(QStringLiteral("id")).toString();
        node.params = object.value(QStringLiteral("params")).toObject();
        if (node.stage.isEmpty()) {
            if (error) *error = QStringLiteral("%1: a stage has no id").arg(origin);
            return std::nullopt;
        }
        node.id = nodeIdFor(node.stage, i, seen);
        seen.insert(node.stage);
        graph.nodes.append(node);
    }
    for (int i = 0; i + 1 < graph.nodes.size(); ++i)
        graph.wires.append(GraphWire{graph.nodes.at(i).id, graph.nodes.at(i + 1).id, 0, 0});
    return graph;
}

std::optional<GraphDocument> GraphDocument::fromFile(const QString& path, QString* error) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("%1: cannot be read").arg(path);
        return std::nullopt;
    }
    return fromJson(file.readAll(), path, error);
}

QJsonObject GraphDocument::toJson() const {
    QJsonObject root;
    root.insert(QStringLiteral("version"), kGraphVersion);
    root.insert(QStringLiteral("id"), id);
    root.insert(QStringLiteral("name"), name);
    if (!note.isEmpty()) root.insert(QStringLiteral("note"), note);
    if (!matchSatellite.isEmpty() || matchSymbolRate > 0.0) {
        QJsonObject match;
        if (!matchSatellite.isEmpty()) match.insert(QStringLiteral("satellite"), matchSatellite);
        if (matchSymbolRate > 0.0) match.insert(QStringLiteral("symbolRate"), matchSymbolRate);
        root.insert(QStringLiteral("match"), match);
    }
    // Only written when the document asks for something other than the default, so saving a file
    // from the canvas does not add a line that says "one thread" to every chain.
    if (threads > 0) root.insert(QStringLiteral("threads"), threads);
    if (edgeDepth != 2) root.insert(QStringLiteral("edgeDepth"), edgeDepth);
    QJsonArray nodeArray;
    for (const auto& node : nodes) {
        QJsonObject o;
        o.insert(QStringLiteral("id"), node.id);
        // The stage is written only when it differs from the node id, so a chain reads as a list of
        // stage names with the occasional rename rather than the same string twice on every line.
        if (node.stage != node.id) o.insert(QStringLiteral("stage"), node.stage);
        else o.insert(QStringLiteral("stage"), node.stage);
        if (!node.params.isEmpty()) o.insert(QStringLiteral("params"), node.params);
        if (node.placed) {
            o.insert(QStringLiteral("x"), node.x);
            o.insert(QStringLiteral("y"), node.y);
        }
        nodeArray.append(o);
    }
    root.insert(QStringLiteral("nodes"), nodeArray);

    QJsonArray wireArray;
    for (const auto& wire : wires) {
        QJsonObject o;
        o.insert(QStringLiteral("from"), wire.from);
        o.insert(QStringLiteral("to"), wire.to);
        if (wire.fromPort != 0) o.insert(QStringLiteral("fromPort"), wire.fromPort);
        if (wire.toPort != 0) o.insert(QStringLiteral("toPort"), wire.toPort);
        wireArray.append(o);
    }
    root.insert(QStringLiteral("wires"), wireArray);
    return root;
}

}  // namespace nadir
