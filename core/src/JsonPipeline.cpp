// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#include <nadir/core/JsonPipeline.h>

#include <nadir/core/PluginRegistry.h>
#include <nadir/sdk/IDspStage.h>
#include <nadir/sdk/IHost.h>

#include <QDir>
#include <QHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <algorithm>
#include <chrono>
#include <cmath>

namespace nadir {

namespace {

nadir::sdk::Buffer::Kind kindFromName(const QString& name) {
    if (name == QLatin1String("iq")) return nadir::sdk::Buffer::Kind::Iq;
    if (name == QLatin1String("soft")) return nadir::sdk::Buffer::Kind::Soft;
    if (name == QLatin1String("bits")) return nadir::sdk::Buffer::Kind::Bits;
    if (name == QLatin1String("bytes")) return nadir::sdk::Buffer::Kind::Bytes;
    return nadir::sdk::Buffer::Kind::None;
}

// FNV-1a over whatever the buffer holds. Not a checksum for storage -- there is no such thing here --
// but the cheapest way for a test or a report to say "this node produced the same bytes as it did
// when the two branches were run separately", which is the property the graph contract is about.
constexpr quint64 kFnvOffset = 1469598103934665603ull;
constexpr quint64 kFnvPrime = 1099511628211ull;

template <typename T>
void fnvOver(quint64& hash, const std::vector<T>& values) {
    const auto* p = reinterpret_cast<const unsigned char*>(values.data());
    const std::size_t bytes = values.size() * sizeof(T);
    for (std::size_t i = 0; i < bytes; ++i) {
        hash ^= p[i];
        hash *= kFnvPrime;
    }
}

quint64 hashOf(const nadir::sdk::Buffer& buffer) {
    quint64 hash = kFnvOffset;
    fnvOver(hash, buffer.iq);
    fnvOver(hash, buffer.soft);
    fnvOver(hash, buffer.bytes);
    return hash;
}

quint64 sizeOf(const nadir::sdk::Buffer& buffer) {
    return quint64(buffer.iq.size() + buffer.soft.size() + buffer.bytes.size());
}

}  // namespace

namespace sdk {
const char* kindName(Buffer::Kind kind) {
    switch (kind) {
    case Buffer::Kind::Iq: return "iq";
    case Buffer::Kind::Soft: return "soft";
    case Buffer::Kind::Bits: return "bits";
    case Buffer::Kind::Bytes: return "bytes";
    case Buffer::Kind::None: break;
    }
    return "none";
}
}  // namespace sdk

std::optional<JsonPipelineSpec> JsonPipelineSpec::fromJson(const QByteArray& json, const QString& origin,
                                                           QString* error) {
    auto graph = GraphDocument::fromJson(json, origin, error);
    if (!graph) return std::nullopt;

    JsonPipelineSpec spec;
    spec.path = origin;
    spec.id = graph->id;
    spec.name = graph->name;
    spec.note = graph->note;
    spec.matchSatellite = graph->matchSatellite;
    spec.matchSymbolRate = graph->matchSymbolRate;
    spec.graph = std::move(*graph);

    // The linear projection, in document order: a caller that wants "the stages, in order" gets the
    // answer a list document would have given.
    for (const auto& node : spec.graph.nodes)
        spec.stages.append(StageSpec{node.stage, node.params});
    return spec;
}

std::optional<JsonPipelineSpec> JsonPipelineSpec::fromFile(const QString& path, QString* error) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("%1: cannot be read").arg(path);
        return std::nullopt;
    }
    return fromJson(file.readAll(), path, error);
}

bool JsonPipelineSpec::matches(const nadir::sdk::SessionConfig& config) const {
    if (matchSatellite.isEmpty() && matchSymbolRate <= 0.0) return false;   // a bench chain, never selected
    if (!matchSatellite.isEmpty()
        && !config.satelliteName.contains(matchSatellite, Qt::CaseInsensitive)) return false;
    if (matchSymbolRate > 0.0 && std::abs(config.symbolRate - matchSymbolRate) > 1.0) return false;
    return true;
}

QVector<JsonPipelineSpec> loadJsonPipelines(const QString& directory, QStringList* errors) {
    QVector<JsonPipelineSpec> out;
    QDir dir(directory);
    if (!dir.exists()) return out;
    for (const auto& entry : dir.entryInfoList({QStringLiteral("*.json")}, QDir::Files, QDir::Name)) {
        // Layout sidecars live beside the documents and are not documents; loading one would report
        // "no nodes and no stages" for a file that was never meant to be a chain.
        if (entry.fileName().endsWith(QLatin1String(".layout.json"))) continue;
        QString error;
        auto spec = JsonPipelineSpec::fromFile(entry.absoluteFilePath(), &error);
        if (!spec) {
            if (errors) errors->append(error);
            continue;
        }
        out.append(*spec);
    }
    return out;
}

JsonPipeline::JsonPipeline(JsonPipelineSpec spec) : spec_(std::move(spec)) {}

void JsonPipeline::configure(nadir::sdk::IHost* host, const nadir::sdk::SessionConfig& config) {
    host_ = host;
    config_ = config;
    built_ = false;
    nodes_.clear();
    order_.clear();
    buildGraph();
}

int JsonPipeline::indexOf(const QString& nodeId) const {
    for (int i = 0; i < int(nodes_.size()); ++i)
        if (nodes_[size_t(i)].spec.id == nodeId) return i;
    return -1;
}

void JsonPipeline::buildGraph() {
    built_ = false;
    auto& registry = PluginRegistry::instance();
    const auto& graph = spec_.graph;

    if (graph.nodes.isEmpty()) {
        if (host_) host_->status(nadir::sdk::Level::Error,
                                QStringLiteral("pipeline %1: the document names no nodes").arg(spec_.id));
        return;
    }

    // One instance per node. The same stage can appear twice (two slicers, two demodulators), which
    // is the reason a node carries its own id rather than being identified by the stage it runs.
    for (const auto& spec : graph.nodes) {
        const auto info = registry.stageInfo(spec.stage);
        if (info.id.isEmpty()) {
            if (host_)
                host_->status(nadir::sdk::Level::Error,
                              QStringLiteral("pipeline %1: no stage named %2 (node %3)")
                                  .arg(spec_.id, spec.stage, spec.id));
            return;
        }
        if (info.role == nadir::sdk::StageRole::Output && !info.sink) {
            if (host_)
                host_->status(nadir::sdk::Level::Error,
                              QStringLiteral("pipeline %1: %2 is an output but is not marked as a sink")
                                  .arg(spec_.id, spec.stage));
            return;
        }

        Node node;
        node.spec = spec;
        node.stage = registry.createStage(spec.stage);
        if (!node.stage) {
            if (host_)
                host_->status(nadir::sdk::Level::Error,
                              QStringLiteral("pipeline %1: %2 could not be created").arg(spec_.id, spec.stage));
            return;
        }
        if (host_) node.stage->attach(host_);

        // The session facts a stage may need (a filter needs the rates, a recorder needs the sample
        // rate) are handed to every stage, so a chain file does not have to restate them per stage
        // and cannot disagree with the receiver about them.
        QJsonObject params = spec.params;
        if (!params.contains(QStringLiteral("sampleRate")))
            params.insert(QStringLiteral("sampleRate"), config_.sampleRate);
        if (!params.contains(QStringLiteral("symbolRate")))
            params.insert(QStringLiteral("symbolRate"), config_.symbolRate);
        if (!params.contains(QStringLiteral("satellite")))
            params.insert(QStringLiteral("satellite"), config_.satelliteName);
        if (!params.contains(QStringLiteral("sessionSampleRate")))
            params.insert(QStringLiteral("sessionSampleRate"), config_.sampleRate);
        if (!node.stage->configure(params)) {
            if (host_)
                host_->status(nadir::sdk::Level::Error,
                              QStringLiteral("pipeline %1: %2 rejected its parameters (node %3)")
                                  .arg(spec_.id, spec.stage, spec.id));
            return;
        }
        nodes_.push_back(std::move(node));
    }

    // Wiring: both ends have to exist. A typo in one end is the most common way a hand-written
    // document fails, and naming the end is the whole value of checking before the samples arrive.
    for (const auto& wire : graph.wires) {
        if (indexOf(wire.from) < 0 || indexOf(wire.to) < 0) {
            if (host_)
                host_->status(nadir::sdk::Level::Error,
                              QStringLiteral("pipeline %1: a wire names a node that is not there (%2 -> %3)")
                                  .arg(spec_.id, wire.from, wire.to));
            return;
        }
    }

    QStringList ids;
    QString cycle;
    QVector<int> sequence;
    if (!topologicalOrder(&sequence, &cycle)) {
        if (host_)
            host_->status(nadir::sdk::Level::Error,
                          QStringLiteral("pipeline %1: the wiring has a loop through %2. Feedback belongs "
                                         "inside a stage; between two nodes it makes the block order "
                                         "undefined")
                              .arg(spec_.id, cycle));
        return;
    }

    // The order is needed by the kind pass below, which walks it to propagate "produces what it
    // takes" through a pass-through node.
    order_ = sequence;
    for (int index : sequence) ids << nodes_[size_t(index)].spec.id;

    // Ports and entry. A node that takes more than one wire has to have said it can; a document has
    // to have exactly one node with nothing wired into it, because that is where the samples enter.
    int sources = 0;
    for (const auto& node : nodes_) {
        const auto info = registry.stageInfo(node.spec.stage);
        const int wiresIn = int(graph.wiresInto(node.spec.id).size());
        if (wiresIn > 1 && info.inputs != 0) {
            if (host_)
                host_->status(nadir::sdk::Level::Error,
                              QStringLiteral("pipeline %1: %2 wires feed %3, which takes one input")
                                  .arg(spec_.id).arg(wiresIn).arg(node.spec.id));
            return;
        }
        if (wiresIn == 0) ++sources;
    }
    if (sources != 1) {
        if (host_)
            host_->status(nadir::sdk::Level::Error,
                          QStringLiteral("pipeline %1: %2 nodes take no input; a chain has exactly one place "
                                         "the samples enter")
                              .arg(spec_.id).arg(sources));
        return;
    }

    // Kinds, in execution order, so a node that passes its input through unchanged (`blocks.sync`)
    // hands the right kind downstream. Checking this in document order would get the answer wrong
    // for a graph whose nodes are written in a different order than they run.
    QHash<QString, nadir::sdk::Buffer::Kind> produced;
    for (int index : order_) {
        const auto& node = nodes_[size_t(index)];
        const auto info = registry.stageInfo(node.spec.stage);
        const auto incoming = graph.wiresInto(node.spec.id);

        // A node with nothing wired into it reads the receiver's block, which is IQ.
        auto kind = nadir::sdk::Buffer::Kind::Iq;
        QString upstream = QStringLiteral("the receiver");
        if (!incoming.isEmpty()) {
            upstream = incoming.first().from;
            kind = produced.value(upstream, nadir::sdk::Buffer::Kind::Iq);
            // A join cannot mix kinds: there is no element that is both a bit and a sample.
            for (const auto& wire : incoming) {
                const auto other = produced.value(wire.from, nadir::sdk::Buffer::Kind::Iq);
                if (other != kind) {
                    if (host_)
                        host_->status(nadir::sdk::Level::Error,
                                      QStringLiteral("pipeline %1: %2 is fed %3 from %4 and %5 from %6, "
                                                     "which cannot be joined")
                                          .arg(spec_.id, node.spec.id, nadir::sdk::kindName(kind),
                                               wire.from, nadir::sdk::kindName(other), incoming.first().from));
                    return;
                }
            }
        }
        if (info.accepts != nadir::sdk::Buffer::Kind::None && info.accepts != kind) {
            if (host_)
                host_->status(nadir::sdk::Level::Error,
                              QStringLiteral("pipeline %1: %2 produces %3 but %4 takes %5")
                                  .arg(spec_.id, upstream, nadir::sdk::kindName(kind), node.spec.id,
                                       nadir::sdk::kindName(info.accepts)));
            return;
        }
        produced.insert(node.spec.id,
                        info.produces == nadir::sdk::Buffer::Kind::None ? kind : info.produces);
    }

    built_ = true;
    const auto sinks = int(std::count_if(nodes_.begin(), nodes_.end(), [&](const Node& n) {
        const auto info = registry.stageInfo(n.spec.stage);
        return info.sink;
    }));
    if (host_)
        host_->status(nadir::sdk::Level::Info,
                      QStringLiteral("pipeline %1: %2 nodes, %3 wires, %4 sink(s), order %5")
                          .arg(spec_.id).arg(nodes_.size()).arg(graph.wires.size()).arg(sinks)
                          .arg(ids.join(QStringLiteral(" > "))));
}

bool JsonPipeline::topologicalOrder(QVector<int>* sequenceOut, QString* error) const {
    const auto count = int(nodes_.size());
    QVector<int> indegree(count, 0);
    QVector<QVector<int>> next(count);
    for (const auto& wire : spec_.graph.wires) {
        const int from = indexOf(wire.from);
        const int to = indexOf(wire.to);
        if (from < 0 || to < 0) continue;
        ++indegree[to];
        next[from].append(to);
    }

    QVector<int> ready;
    for (int i = 0; i < count; ++i)
        if (indegree[i] == 0) ready.append(i);
    // Deterministic: ties are broken by document order, so two runs of the same document call the
    // stages in the same sequence and a timing report means something.
    std::sort(ready.begin(), ready.end());

    QVector<int> sequence;
    while (!ready.isEmpty()) {
        const int current = ready.takeFirst();
        sequence.append(current);
        for (int downstream : next[current]) {
            if (--indegree[downstream] == 0) {
                ready.append(downstream);
                std::sort(ready.begin(), ready.end());
            }
        }
    }

    if (sequence.size() != count) {
        QStringList stuck;
        for (int i = 0; i < count; ++i)
            if (indegree[i] > 0) stuck << nodes_[size_t(i)].spec.id;
        if (error) *error = stuck.join(QStringLiteral(", "));
        return false;
    }

    if (sequenceOut) *sequenceOut = sequence;
    return true;
}

void JsonPipeline::start() {
    started_ = true;
    blocks_ = 0;
}

void JsonPipeline::stop() {
    started_ = false;
}

void JsonPipeline::reset() {
    for (auto& node : nodes_) {
        node.stage->reset();
        node.nanoseconds = 0;
        node.calls = 0;
        node.hash = 0;
        node.produced = 0;
        node.out.clear();
    }
    source_.clear();
    merged_.clear();
    blocks_ = 0;
}

void JsonPipeline::process(const nadir::sdk::SampleBlockPtr& block) {
    if (!built_ || !block || block->empty()) return;
    ++blocks_;

    // The block is copied once, into the buffer the source node reads. Every other node reads what
    // an upstream node produced, which is what keeps the inter-node traffic to one buffer per node.
    source_.kind = nadir::sdk::Buffer::Kind::Iq;
    source_.iq = *block;

    for (int index : order_) {
        Node& node = nodes_[size_t(index)];
        const auto incoming = spec_.graph.wiresInto(node.spec.id);

        const nadir::sdk::Buffer* input = nullptr;
        if (incoming.isEmpty()) {
            input = &source_;
        } else if (incoming.size() == 1) {
            const int from = indexOf(incoming.first().from);
            if (from < 0) return;
            input = &nodes_[size_t(from)].out;
        } else {
            // A join. Ports give the order, because "which input came first" is exactly the question
            // a merge has to answer and the wire says it explicitly.
            QVector<GraphWire> ordered = incoming;
            std::stable_sort(ordered.begin(), ordered.end(),
                             [](const GraphWire& a, const GraphWire& b) { return a.toPort < b.toPort; });
            merged_.clear();
            for (const auto& wire : ordered) {
                const int from = indexOf(wire.from);
                if (from < 0) return;
                const auto& part = nodes_[size_t(from)].out;
                if (merged_.kind != part.kind) {
                    if (host_)
                        host_->status(nadir::sdk::Level::Error,
                                      QStringLiteral("pipeline %1: %2 is fed %3 and %4, which cannot be joined")
                                          .arg(spec_.id, node.spec.id, nadir::sdk::kindName(merged_.kind),
                                               nadir::sdk::kindName(part.kind)));
                    return;
                }
                merged_.iq.insert(merged_.iq.end(), part.iq.begin(), part.iq.end());
                merged_.soft.insert(merged_.soft.end(), part.soft.begin(), part.soft.end());
                merged_.bytes.insert(merged_.bytes.end(), part.bytes.begin(), part.bytes.end());
            }
            input = &merged_;
        }

        node.out.clear();
        const auto started = std::chrono::steady_clock::now();
        const bool ok = node.stage->process(*input, node.out);
        const auto finished = std::chrono::steady_clock::now();
        node.nanoseconds +=
            std::chrono::duration_cast<std::chrono::nanoseconds>(finished - started).count();
        ++node.calls;
        if (!ok) {
            // The stage has already said what was wrong. Dropping the block keeps the process alive
            // and the diagnostics honest: a chain that stops silently is worse than one that reports.
            if (host_)
                host_->status(nadir::sdk::Level::Warn,
                              QStringLiteral("pipeline %1: %2 rejected its input on block %3")
                                  .arg(spec_.id, node.spec.id).arg(blocks_));
            return;
        }
        node.hash = hashOf(node.out);
        node.produced = sizeOf(node.out);
    }
}

void JsonPipeline::flush() {
    // Output stages may hold a file open (a WAV header cannot be written before the length is
    // known); give every node the end-of-stream notification in the order it ran.
    for (int index : order_) nodes_[size_t(index)].stage->finish();
}

QStringList JsonPipeline::executionOrder() const {
    QStringList ids;
    for (int index : order_) ids << nodes_[size_t(index)].spec.id;
    return ids;
}

QJsonObject JsonPipeline::describe() const {
    QJsonObject o;
    o.insert(QStringLiteral("file"), spec_.path);
    o.insert(QStringLiteral("nodes"), static_cast<int>(nodes_.size()));
    o.insert(QStringLiteral("wires"), static_cast<int>(spec_.graph.wires.size()));
    o.insert(QStringLiteral("linear"), spec_.graph.wasLinear);
    o.insert(QStringLiteral("blocks"), static_cast<qint64>(blocks_));

    QJsonArray chain;
    for (const auto& stage : spec_.stages) chain.append(stage.id);
    o.insert(QStringLiteral("chain"), chain);

    // Per node: what it produced, how long it took, and a hash of the output. The timing is what
    // answers "why is this chain slow"; the hash is what lets two runs be compared without keeping
    // the samples.
    QJsonArray nodes;
    for (int index : order_) {
        const auto& node = nodes_[size_t(index)];
        QJsonObject entry;
        entry.insert(QStringLiteral("id"), node.spec.id);
        entry.insert(QStringLiteral("stage"), node.spec.stage);
        entry.insert(QStringLiteral("calls"), static_cast<qint64>(node.calls));
        entry.insert(QStringLiteral("ns"), static_cast<qint64>(node.nanoseconds));
        entry.insert(QStringLiteral("produced"), static_cast<qint64>(node.produced));
        entry.insert(QStringLiteral("hash"), QString::number(node.hash, 16));
        nodes.append(entry);
    }
    o.insert(QStringLiteral("nodeOrder"), nodes);
    return o;
}

}  // namespace nadir
