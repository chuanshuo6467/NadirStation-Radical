// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The graph contract, checked rather than asserted.
//
// Four claims, each one the reason the graph form exists rather than a list:
//
//   a fan-out gives both readers the same bytes       (carrier -> slicer.bits and slicer.soft)
//   two branches equal two separate runs              (the same nodes, wired twice, byte for byte)
//   a loop is refused by naming a node in it          (not by hanging, and not by a stack overflow)
//   a list document converts without changing a byte  (the linear form is the degenerate graph)
//
// The signal is made here, so a failure is a wiring failure and not a missing recording.

#include <nadir/core/Graph.h>
#include <nadir/core/JsonPipeline.h>
#include <nadir/core/PluginRegistry.h>
#include <nadir/sdk/IDspStage.h>

#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

// Records what the pipeline reports, because most of these decisions are sentences rather than
// return values: a loop has no error code, it has a node named in a status line.
class TestHost final : public nadir::sdk::IHost {
public:
    void status(nadir::sdk::Level level, const QString& text) override {
        if (level == nadir::sdk::Level::Error) {
            ++errors;
            lastError = text;
        }
    }
    void log(const QString&) override {}
    QString outputRoot() const override { return QDir::tempPath(); }
    QString sessionDirectory() override { return QDir::tempPath(); }
    void constellation(const nadir::sdk::SampleBlockPtr&) override {}
    void statistics(int, int, int, float, float) override {}
    void imagePreview(const QString&, const QStringList&) override {}
    void images(const QString&, const QStringList&) override {}
    void liveImage(const QString&, const QImage&, const QString&) override {}
    bool exportFrames() const override { return false; }
    void archiveFrame(const QString&, const QByteArray&) override {}
    void event(const QString&, const QVariant&) override {}
    void diagnostics(const QVariant&) override {}
    QString satelliteName() const override { return QStringLiteral("TEST"); }
    QString gk2aKeyPath() const override { return {}; }
    bool frameExportEnabled() const override { return false; }

    int errors = 0;
    QString lastError;
};

QString pipelineDir() {
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("pipelines"));
}

// One block of a BPSK signal at 4 samples per symbol, made the way the transmitter side of the bench
// test makes it: through map.bpsk, so the graph test does not need a recording either.
nadir::sdk::SampleBlockPtr makeBlock() {
    auto& registry = nadir::PluginRegistry::instance();
    auto mapper = registry.createStage(QStringLiteral("map.bpsk"));
    if (!mapper) return nullptr;
    QJsonObject params;
    params.insert(QStringLiteral("samplesPerSymbol"), 4);
    params.insert(QStringLiteral("alpha"), 0.35);
    params.insert(QStringLiteral("span"), 0);
    params.insert(QStringLiteral("carrierOffset"), 0.0);
    if (!mapper->configure(params)) return nullptr;

    nadir::sdk::Buffer bits;
    bits.kind = nadir::sdk::Buffer::Kind::Bits;
    bits.bytes.resize(4000);
    for (std::size_t i = 0; i < bits.bytes.size(); ++i)
        bits.bytes[i] = static_cast<std::uint8_t>((i * 2654435761u) >> 13 & 1u);

    nadir::sdk::Buffer signal;
    if (!mapper->process(bits, signal)) return nullptr;
    return std::make_shared<nadir::sdk::SampleBlock>(std::move(signal.iq));
}

// The last node's output hash, which is what "the same bytes" means here.
QString hashOfLastNode(const QJsonObject& described) {
    const auto nodes = described.value(QStringLiteral("nodeOrder")).toArray();
    if (nodes.isEmpty()) return {};
    return nodes.last().toObject().value(QStringLiteral("hash")).toString();
}

QString hashOfNode(const QJsonObject& described, const QString& id) {
    for (const auto& value : described.value(QStringLiteral("nodeOrder")).toArray()) {
        const auto entry = value.toObject();
        if (entry.value(QStringLiteral("id")).toString() == id)
            return entry.value(QStringLiteral("hash")).toString();
    }
    return {};
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);

    auto& registry = nadir::PluginRegistry::instance();
    registry.setSearchPaths({QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("plugins"))});
    registry.scan();
    if (registry.stages().isEmpty()) {
        std::printf("no stages loaded; the dsp_stages plugin is missing\n");
        return 2;
    }

    const auto block = makeBlock();
    if (!block) {
        std::printf("could not make a test signal\n");
        return 2;
    }

    // 1. A document written as a list is read as the path it implies, and runs.
    QString error;
    auto listSpec = nadir::JsonPipelineSpec::fromFile(pipelineDir() + QStringLiteral("/psk-bench.json"), &error);
    if (!listSpec) {
        std::printf("cannot read psk-bench: %s\n", qUtf8Printable(error));
        return 2;
    }
    check(listSpec->graph.wasLinear, "a stages[] document is recognised as the linear form");
    check(listSpec->graph.nodes.size() == listSpec->stages.size(), "every stage became a node");
    check(listSpec->graph.wires.size() + 1 == listSpec->graph.nodes.size(),
          "a linear document becomes a path, one wire per adjacent pair");
    check(listSpec->graph.sources().size() == 1, "the path has exactly one entry");

    TestHost host;
    nadir::JsonPipeline linear(*listSpec);
    linear.configure(&host, nadir::sdk::SessionConfig{});
    linear.start();
    linear.process(block);
    const auto linearOrder = linear.executionOrder();
    check(linearOrder.size() == 4, "the linear chain runs all four nodes");
    const auto linearHash = hashOfLastNode(linear.describe());
    check(!linearHash.isEmpty() && linearHash != QStringLiteral("0"),
          "the linear chain produced output at its last node");
    std::printf("      linear order: %s\n", qUtf8Printable(linearOrder.join(QStringLiteral(" > "))));

    // 2. The graph form: one node fanned out to two readers.
    auto forkSpec = nadir::JsonPipelineSpec::fromFile(pipelineDir() + QStringLiteral("/psk-fork.json"), &error);
    if (!forkSpec) {
        std::printf("cannot read psk-fork: %s\n", qUtf8Printable(error));
        return 2;
    }
    check(!forkSpec->graph.wasLinear, "a nodes[] document is read as a graph");
    check(forkSpec->graph.nodes.size() == 5, "five nodes");
    check(forkSpec->graph.wires.size() == 4, "four wires, one of them a fan-out");

    TestHost forkHost;
    nadir::JsonPipeline fork(*forkSpec);
    fork.configure(&forkHost, nadir::sdk::SessionConfig{});
    check(forkHost.errors == 0, "the graph configures without an error");
    fork.start();
    fork.process(block);
    const auto forkOrder = fork.executionOrder();
    check(forkOrder.size() == 5, "all five nodes ran");
    std::printf("      graph order:  %s\n", qUtf8Printable(forkOrder.join(QStringLiteral(" > "))));

    // Every node before a reader has already run: that is the lockstep contract in one check.
    check(forkOrder.indexOf(QStringLiteral("carrier")) < forkOrder.indexOf(QStringLiteral("hard"))
              && forkOrder.indexOf(QStringLiteral("carrier")) < forkOrder.indexOf(QStringLiteral("soft")),
          "both readers run after the node that feeds them");

    for (const auto& node : {QStringLiteral("agc"), QStringLiteral("timing"), QStringLiteral("carrier"),
                             QStringLiteral("hard"), QStringLiteral("soft")})
        check(!hashOfNode(fork.describe(), node).isEmpty(),
              qUtf8Printable(QStringLiteral("node %1 produced output").arg(node)));

    // 3. The claim the whole thing rests on: branching does not change the answer. The hard branch
    // reads the same bytes as a chain that never branched at all.
    const auto hardFromGraph = hashOfNode(fork.describe(), QStringLiteral("hard"));
    const auto hardFromList = hashOfNode(linear.describe(), QStringLiteral("slicer.bits"));
    check(!hardFromGraph.isEmpty() && hardFromGraph == hardFromList,
          "the branch and the unbranched chain produce identical bytes");
    std::printf("      hard branch %s, linear slicer.bits %s\n", qUtf8Printable(hardFromGraph),
                qUtf8Printable(hardFromList));

    const auto softHash = hashOfNode(fork.describe(), QStringLiteral("soft"));
    check(!softHash.isEmpty() && softHash != hardFromGraph,
          "the soft branch is a different product, so the fan-out really fed two nodes");

    // 4. A loop is refused, and the refusal names a node in it.
    QByteArray loop = R"({
      "id": "loop-bench",
      "nodes": [ { "id": "a", "stage": "agc.power" },
                 { "id": "b", "stage": "slicer.bits" },
                 { "id": "c", "stage": "slicer.soft" } ],
      "wires": [ { "from": "a", "to": "b" }, { "from": "b", "to": "c" }, { "from": "c", "to": "b" } ]
    })";
    auto loopSpec = nadir::JsonPipelineSpec::fromJson(loop, QStringLiteral("loop-bench"), &error);
    if (!loopSpec) {
        std::printf("the loop document did not parse: %s\n", qUtf8Printable(error));
        return 2;
    }
    TestHost loopHost;
    nadir::JsonPipeline looped(*loopSpec);
    looped.configure(&loopHost, nadir::sdk::SessionConfig{});
    check(loopHost.errors > 0, "a loop is refused");
    check(loopHost.lastError.contains(QStringLiteral("loop")), "the refusal says it is a loop");
    check(loopHost.lastError.contains(QStringLiteral("b")) || loopHost.lastError.contains(QStringLiteral("c")),
          "the refusal names a node in the loop");
    std::printf("      refused with: %s\n", qUtf8Printable(loopHost.lastError));
    check(looped.executionOrder().isEmpty(), "a refused graph has no execution order");

    // 5. A self-wire is refused in the document, before any stage is built.
    QByteArray selfWire = R"({
      "id": "self-bench",
      "nodes": [ { "id": "a", "stage": "agc.power" }, { "id": "b", "stage": "slicer.bits" } ],
      "wires": [ { "from": "a", "to": "b" }, { "from": "a", "to": "a" } ]
    })";
    auto selfSpec = nadir::JsonPipelineSpec::fromJson(selfWire, QStringLiteral("self-bench"), &error);
    check(!selfSpec.has_value(), "a node wired to itself is refused when the document is read");
    check(error.contains(QStringLiteral("itself")), "and the reason says so");

    // 6. A wire to a node that is not there names the end that is wrong.
    QByteArray dangling = R"({
      "id": "dangling-bench",
      "nodes": [ { "id": "a", "stage": "agc.power" } ],
      "wires": [ { "from": "a", "to": "typo" } ]
    })";
    auto danglingSpec = nadir::JsonPipelineSpec::fromJson(dangling, QStringLiteral("dangling-bench"), &error);
    check(!danglingSpec.has_value(), "a wire to a missing node is refused when the document is read");
    check(error.contains(QStringLiteral("typo")), "and the message names the node it could not find");

    // 7. Kinds are checked along the wires, not by position: fir.rrc produces IQ and output.bits
    // takes bits, so a wire between them has to be refused with both kinds named.
    QByteArray mismatch = R"({
      "id": "mismatch-bench",
      "nodes": [ { "id": "filter", "stage": "fir.rrc" }, { "id": "out", "stage": "output.bits" } ],
      "wires": [ { "from": "filter", "to": "out" } ]
    })";
    auto mismatchSpec = nadir::JsonPipelineSpec::fromJson(mismatch, QStringLiteral("mismatch-bench"), &error);
    if (!mismatchSpec) {
        std::printf("the mismatch document did not parse: %s\n", qUtf8Printable(error));
        return 2;
    }
    TestHost mismatchHost;
    nadir::JsonPipeline broken(*mismatchSpec);
    broken.configure(&mismatchHost, nadir::sdk::SessionConfig{});
    check(mismatchHost.errors > 0, "a wire between mismatched kinds is refused");
    check(mismatchHost.lastError.contains(QStringLiteral("iq"))
              && mismatchHost.lastError.contains(QStringLiteral("bits")),
          "the refusal names both kinds");
    std::printf("      refused with: %s\n", qUtf8Printable(mismatchHost.lastError));

    // 8. A join needs the sync node, and two wires into an ordinary stage are refused by name.
    QByteArray twoIntoOne = R"({
      "id": "join-bench",
      "nodes": [ { "id": "a", "stage": "agc.power" }, { "id": "b", "stage": "agc.power" },
                 { "id": "c", "stage": "slicer.bits" } ],
      "wires": [ { "from": "a", "to": "c" }, { "from": "b", "to": "c" } ]
    })";
    auto joinSpec = nadir::JsonPipelineSpec::fromJson(twoIntoOne, QStringLiteral("join-bench"), &error);
    if (!joinSpec) {
        std::printf("the join document did not parse: %s\n", qUtf8Printable(error));
        return 2;
    }
    TestHost joinHost;
    nadir::JsonPipeline joined(*joinSpec);
    joined.configure(&joinHost, nadir::sdk::SessionConfig{});
    check(joinHost.errors > 0, "two wires into a one-input stage is refused");
    check(joinHost.lastError.contains(QStringLiteral("one input")), "the refusal says it takes one input");

    // 9. The same two wires through blocks.sync are accepted, which is what makes it a stage.
    // One entry, two paths to the same join: the filter branch and the unfiltered one. Two entries
    // would be two sources, and a chain has exactly one place its samples enter.
    QByteArray syncJoin = R"({
      "id": "sync-bench",
      "nodes": [ { "id": "a", "stage": "agc.power" }, { "id": "b", "stage": "fir.rrc" },
                 { "id": "join", "stage": "blocks.sync" }, { "id": "c", "stage": "slicer.bits" } ],
      "wires": [ { "from": "a", "to": "b" },
                 { "from": "a", "to": "join", "toPort": 0 },
                 { "from": "b", "to": "join", "toPort": 1 },
                 { "from": "join", "to": "c" } ]
    })";
    auto syncSpec = nadir::JsonPipelineSpec::fromJson(syncJoin, QStringLiteral("sync-bench"), &error);
    if (!syncSpec) {
        std::printf("the sync document did not parse: %s\n", qUtf8Printable(error));
        return 2;
    }
    TestHost syncHost;
    nadir::JsonPipeline synced(*syncSpec);
    synced.configure(&syncHost, nadir::sdk::SessionConfig{});
    check(syncHost.errors == 0, "two wires through blocks.sync are accepted");
    synced.start();
    synced.process(block);
    const auto joinHash = hashOfNode(synced.describe(), QStringLiteral("join"));
    check(!joinHash.isEmpty(), "the joined node produced output");
    // Two identical inputs joined is twice the length: the node after it slices twice as many symbols.
    std::printf("      join order: %s\n", qUtf8Printable(synced.executionOrder().join(QStringLiteral(" > "))));

    // 10. A graph document round-trips through its own JSON without losing the wiring.
    const auto written = forkSpec->graph.toJson();
    auto reread = nadir::GraphDocument::fromJson(QJsonDocument(written).toJson(), QStringLiteral("round-trip"),
                                                 &error);
    check(reread.has_value(), "a graph written by the canvas parses again");
    if (reread) {
        check(reread->nodes.size() == forkSpec->graph.nodes.size(), "the same number of nodes");
        check(reread->wires.size() == forkSpec->graph.wires.size(), "the same number of wires");
        check(!reread->wasLinear, "and it is still a graph, not silently flattened to a list");
    }

    // 11. The list form survives the same trip, as the graph it was read as.
    auto listReread = nadir::GraphDocument::fromJson(QJsonDocument(listSpec->graph.toJson()).toJson(),
                                                     QStringLiteral("list-round-trip"), &error);
    check(listReread.has_value(), "a converted list writes out as a graph");
    if (listReread) {
        check(listReread->nodes.size() == listSpec->graph.nodes.size(), "with every node");
        check(listReread->wires.size() == listSpec->graph.wires.size(), "and every implied wire");
    }

    // 12. The scheduler is not part of the contract: the same document with four workers and a
    // three-block edge has to produce the same bytes, node for node, as the in-order loop. If this
    // fails, the difference is either a stage that is not reentrant across blocks or the runner
    // giving a node a block out of order -- and both are the graph's problem, not a timing nuance.
    auto threadedDoc = forkSpec->graph.toJson();
    threadedDoc.insert(QStringLiteral("threads"), 4);
    threadedDoc.insert(QStringLiteral("edgeDepth"), 3);
    auto threadedSpec = nadir::JsonPipelineSpec::fromJson(QJsonDocument(threadedDoc).toJson(),
                                                          QStringLiteral("fork-threads"), &error);
    if (!threadedSpec) {
        std::printf("the threaded fork document did not parse: %s\n", qUtf8Printable(error));
        return 2;
    }

    TestHost serialHost;
    nadir::JsonPipeline serial(*forkSpec);
    serial.configure(&serialHost, nadir::sdk::SessionConfig{});
    serial.start();
    for (int i = 0; i < 3; ++i) serial.process(block);
    serial.flush();

    TestHost threadedHost;
    nadir::JsonPipeline concurrently(*threadedSpec);
    concurrently.configure(&threadedHost, nadir::sdk::SessionConfig{});
    check(threadedHost.errors == 0, "a document asking for four workers configures");
    concurrently.start();
    for (int i = 0; i < 3; ++i) concurrently.process(block);
    concurrently.flush();

    const auto concurrent = concurrently.describe();
    check(concurrent.value(QStringLiteral("threads")).toInt() == 4, "four workers were started");
    check(concurrent.value(QStringLiteral("blocks")).toInt() == 3, "all three blocks reached the end");
    bool sameHashes = true;
    for (const auto& node : {QStringLiteral("agc"), QStringLiteral("timing"), QStringLiteral("carrier"),
                             QStringLiteral("hard"), QStringLiteral("soft")}) {
        const auto serialHash = hashOfNode(serial.describe(), node);
        const auto threadedHash = hashOfNode(concurrent, node);
        if (serialHash.isEmpty() || serialHash != threadedHash) {
            sameHashes = false;
            std::printf("      node %s differs: serial %s, threaded %s\n", qUtf8Printable(node),
                        qUtf8Printable(serialHash), qUtf8Printable(threadedHash));
        }
    }
    check(sameHashes, "four workers produce the same bytes as one, node for node");

    // 13. The session can ask for workers too, which is how `--threads` reaches a document that
    // says nothing about scheduling.
    nadir::sdk::SessionConfig threadedSession;
    threadedSession.chainThreads = 2;
    TestHost sessionHost;
    nadir::JsonPipeline fromSession(*forkSpec);
    fromSession.configure(&sessionHost, threadedSession);
    fromSession.start();
    fromSession.process(block);
    fromSession.flush();
    check(fromSession.describe().value(QStringLiteral("threads")).toInt() == 2,
          "a session that asks for two workers gets two");

    std::printf("\n%d check(s) failed\n", failures);
    return failures == 0 ? 0 : 1;
}
