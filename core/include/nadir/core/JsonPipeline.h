// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// A receive chain described as data.
//
// When a downlink is a plain sequence of well-known stages -- filter, carrier loop, timing, decoder
// -- there is no reason for it to be code: the chain is a JSON file naming the stages. A downlink
// that needs its own bookkeeping (frame sync with a scrambler, product assembly, a rescue path) stays
// a plugin, because pretending that is "just wiring" would produce a worse version of the same code.
//
// Two forms, one runner:
//
//   { "id": "lrit-bpsk", "stages": [ { "id": "fir.rrc" }, { "id": "agc.power" } ] }
//
//   { "id": "fy3e-dpt", "nodes": [ { "id": "filter", "stage": "fir.rrc" }, ... ],
//     "wires": [ { "from": "filter", "to": "agc" } ] }
//
// The list form is read as the graph it implies -- a path through the same nodes -- so there is one
// executor and no second definition of what order means. See docs/GRAPH.md for the execution
// contract: every node is called exactly once per block index, after its inputs, never ahead.
//
// Every stage states what it accepts and what it produces; the chain is checked against the registry
// before the first block, so a mis-wired file says which node does not fit instead of failing
// silently somewhere in the middle.

#include <nadir/core/Export.h>
#include <nadir/core/Graph.h>
#include <nadir/core/PluginRegistry.h>
#include <nadir/sdk/IPipeline.h>

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>
#include <vector>

namespace nadir {

struct StageSpec {
    QString id;
    QJsonObject params;
};

struct NADIR_CORE_API JsonPipelineSpec {
    QString id;
    QString name;
    QString note;
    QString path;              // where it was read from, for the log
    QString matchSatellite;    // empty: any spacecraft
    double matchSymbolRate = 0.0;   // 0: any rate

    // The document. `stages` is its linear projection, kept because a caller that only wants the
    // list (a report, a comparison) should not have to walk wires to get it back.
    GraphDocument graph;
    QVector<StageSpec> stages;

    // nullptr-safe parse: returns nothing and fills `error` on a malformed file.
    static std::optional<JsonPipelineSpec> fromJson(const QByteArray& json, const QString& origin, QString* error);
    static std::optional<JsonPipelineSpec> fromFile(const QString& path, QString* error);

    bool matches(const nadir::sdk::SessionConfig& config) const;
};

// Every *.json in `directory`, sorted by name. Files that do not parse are skipped and reported in
// `errors`, so one bad file cannot stop the others from loading.
NADIR_CORE_API QVector<JsonPipelineSpec> loadJsonPipelines(const QString& directory, QStringList* errors);

class NADIR_CORE_API JsonPipeline final : public nadir::sdk::IPipeline {
public:
    explicit JsonPipeline(JsonPipelineSpec spec);

    QString id() const override { return spec_.id; }
    QString linkName() const override { return spec_.name; }
    bool matches(const nadir::sdk::SessionConfig& config) const override { return spec_.matches(config); }

    void configure(nadir::sdk::IHost* host, const nadir::sdk::SessionConfig& config) override;
    void start() override;
    void stop() override;
    void reset() override;
    void process(const nadir::sdk::SampleBlockPtr& block) override;
    void flush() override;
    QJsonObject describe() const override;

    // The node order the executor uses, for a test or a report. Empty until configure().
    QStringList executionOrder() const;

private:
    // One node, its instance, and what it produced on the last block.
    struct Node {
        GraphNode spec;
        nadir::PluginRegistry::StageHandle stage;
        nadir::sdk::Buffer out;
        qint64 nanoseconds = 0;
        quint64 calls = 0;
        quint64 hash = 0;      // FNV-1a of the last output, so two runs can be compared
        quint64 produced = 0;  // elements in the last output
    };

    // Builds the nodes, checks the wiring (kinds, ports, missing stages) and computes the order.
    // Every problem is reported through the host and leaves the pipeline unbuilt.
    void buildGraph();
    // Fills `sequence` with node indices in execution order; fills `error` with the nodes that
    // could not be ordered when the wiring loops.
    bool topologicalOrder(QVector<int>* sequence, QString* error) const;
    int indexOf(const QString& nodeId) const;

    JsonPipelineSpec spec_;
    nadir::sdk::IHost* host_ = nullptr;
    nadir::sdk::SessionConfig config_;
    std::vector<Node> nodes_;
    QVector<int> order_;             // indices into nodes_, in execution order
    nadir::sdk::Buffer source_;      // what the source node reads: the incoming block
    nadir::sdk::Buffer merged_;      // scratch for a node with more than one input
    bool built_ = false;
    bool started_ = false;
    quint64 blocks_ = 0;
};

}  // namespace nadir
