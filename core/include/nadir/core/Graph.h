// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// A chain as a graph, and the document that describes it.
//
// A linear list is the common case, not the only one: FY-3E's two demodulators read one channeliser,
// and a 300 MHz capture holds more than one signal. The graph form is the list plus wires -- the same
// nodes, connected explicitly instead of by position -- so a document that used to say "these seven
// stages, in this order" and a document that says "these seven nodes, wired like this" describe the
// same thing, and the linear one is read as the degenerate case.
//
// What is deliberately *not* here: an execution schedule. This header is the document. The runner in
// JsonPipeline is what turns a topological order into calls, and docs/GRAPH.md is the contract both
// of them obey -- every node is called exactly once per block index, in an order where its inputs
// have already been computed, and never sees block k+1 before k.

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>

namespace nadir {

// The document shape. Bumped when the meaning of a field changes; a document that states a higher
// number is refused by fromJson() rather than read on a guess.
inline constexpr int kGraphVersion = 2;

struct GraphNode {
    QString id;              // unique in the document: "filter", "demod-a"
    QString stage;           // registry id: "fir.rrc", "output.bits"
    QJsonObject params;
    double x = 0.0;
    double y = 0.0;
    bool placed = false;     // false: the document has no layout for this node
};

struct GraphWire {
    QString from;            // producing node
    QString to;              // consuming node
    int fromPort = 0;
    int toPort = 0;
};

struct GraphDocument {
    QString id;
    QString name;
    QString note;
    QString matchSatellite;         // empty: any spacecraft
    double matchSymbolRate = 0.0;   // 0: any rate
    QVector<GraphNode> nodes;
    QVector<GraphWire> wires;
    bool wasLinear = false;         // read from a `stages: []` document

    // How many workers may run the graph at once, and how many blocks a fast node may stay ahead
    // of a slow one. `threads == 0` means "whatever the session says" (1 unless asked); the
    // document states it when a chain is known to have independent branches worth running beside
    // each other, which is a property of the graph and not of the machine.
    int threads = 0;
    int edgeDepth = 2;

    // Reads either form. A `nodes` array is taken as written; a `stages` array is converted into the
    // equivalent linear graph, so a document written before this existed keeps working and the
    // runner has one code path. Every error is a sentence naming the node or the wire.
    static std::optional<GraphDocument> fromJson(const QByteArray& json, const QString& origin, QString* error);
    static std::optional<GraphDocument> fromFile(const QString& path, QString* error);

    // Writes the graph form, layout included. What a save from the canvas produces.
    QJsonObject toJson() const;

    const GraphNode* node(const QString& id) const;
    GraphNode* node(const QString& id);
    // Wires into and out of a node, in document order. The editor and the runner both need these,
    // and both need them to agree, so they are computed the same way here.
    QVector<GraphWire> wiresInto(const QString& nodeId) const;
    QVector<GraphWire> wiresOutOf(const QString& nodeId) const;
    // The nodes that take no input. A document has exactly one, which is where the samples enter.
    QStringList sources() const;

    // Sibling of `GraphDocument.layout.json`: what the canvas arranges is kept beside the document
    // rather than inside it, so dragging a box cannot change what the runner reads.
    static QString layoutPathFor(const QString& documentPath);
};

}  // namespace nadir
