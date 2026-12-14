// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
//
// A graph through the runner, timed: one worker against several, on the same blocks.
//
// Why a tool and not a test: a test says "the same bytes came out", which is the contract, and that
// check lives in tests/graph.cpp. What a test cannot say is whether running two branches beside each
// other is worth anything on this machine, and that is the only reason the scheduler exists. So this
// prints blocks a second and a speed-up, and compares the hashes on the way out -- a number without
// the hash check would be a number for a chain that computed something else.
//
// The chain is the smallest one that has two real branches: an AGC feeding two matched filters, each
// feeding a different slicer. Both branches cost the same, which is what makes the speed-up legible;
// a chain whose branches differ by 20x would report the slow branch's time whatever the scheduler did.
//
//   NadirStation_ChainBench [blocks] [samplesPerBlock] [threads ...]
//
// Defaults: 24 blocks of 262144 samples, workers {1, 2, 4}.

#include <nadir/core/JsonPipeline.h>
#include <nadir/core/PluginRegistry.h>
#include <nadir/sdk/IHost.h>

#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

// A silent host: the bench reports through its own lines, and a pipeline that logs a status line per
// configure would be noise between the numbers.
class QuietHost final : public nadir::sdk::IHost {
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
    QString satelliteName() const override { return QStringLiteral("BENCH"); }
    QString gk2aKeyPath() const override { return {}; }
    bool frameExportEnabled() const override { return false; }

    int errors = 0;
    QString lastError;
};

const char* kChain = R"({
  "id": "bench-fork",
  "nodes": [
    { "id": "agc", "stage": "agc.power" },
    { "id": "filter-a", "stage": "fir.rrc", "params": { "alpha": 0.35, "span": 12 } },
    { "id": "filter-b", "stage": "fir.rrc", "params": { "alpha": 0.35, "span": 12 } },
    { "id": "hard", "stage": "slicer.bits" },
    { "id": "soft", "stage": "slicer.soft" }
  ],
  "wires": [
    { "from": "agc", "to": "filter-a" },
    { "from": "agc", "to": "filter-b" },
    { "from": "filter-a", "to": "hard" },
    { "from": "filter-b", "to": "soft" }
  ]
})";

// The decimator alone: the stage every chain that changes rate runs, and the one where the history
// window used to be shifted by a memmove for every input sample.
const char* kDecimateChain = R"({
  "id": "bench-decimate",
  "nodes": [
    { "id": "decimate", "stage": "fir.decimate", "params": { "factor": 4, "tapsPerPhase": 16 } },
    { "id": "hard", "stage": "slicer.bits" }
  ],
  "wires": [ { "from": "decimate", "to": "hard" } ]
})";

// The carrier loop alone, because it is where a narrowband chain spends most of its time: a BPSK
// Costas followed by the slicer. Two nodes, so the block cost is the loop plus almost nothing.
const char* kCarrierChain = R"({
  "id": "bench-carrier",
  "nodes": [
    { "id": "carrier", "stage": "costas.bpsk" },
    { "id": "hard", "stage": "slicer.bits" }
  ],
  "wires": [ { "from": "carrier", "to": "hard" } ]
})";

// BPSK at four samples per symbol with noise on it: a filter that reads zeros notices nothing, so
// the samples have to be something.
nadir::sdk::SampleBlockPtr makeBlock(std::size_t count, unsigned seed) {
    auto block = std::make_shared<std::vector<std::complex<float>>>(count);
    unsigned state = seed | 1u;
    for (std::size_t i = 0; i < count; ++i) {
        state = state * 1664525u + 1013904223u;
        const float noise = (float(int(state >> 8 & 0xFFFF)) / 32768.0f - 1.0f) * 0.3f;
        const float symbol = ((i / 4) & 1u) ? -1.0f : 1.0f;
        (*block)[i] = {symbol + noise, noise * 0.5f};
    }
    return block;
}

struct Run {
    double seconds = 0.0;
    QJsonObject described;
};

Run runOnce(nadir::JsonPipelineSpec spec, int threads, int depth, const std::vector<nadir::sdk::SampleBlockPtr>& blocks,
            int repeats) {
    QJsonObject doc = spec.graph.toJson();
    doc.insert(QStringLiteral("threads"), threads);
    doc.insert(QStringLiteral("edgeDepth"), depth);
    QString error;
    auto timed = nadir::JsonPipelineSpec::fromJson(QJsonDocument(doc).toJson(), QStringLiteral("bench-fork"), &error);
    Run run;
    if (!timed) {
        std::printf("  threads=%d: the document did not parse: %s\n", threads, qUtf8Printable(error));
        return run;
    }

    QuietHost host;
    nadir::JsonPipeline pipeline(*timed);
    pipeline.configure(&host, nadir::sdk::SessionConfig{});
    if (host.errors > 0) {
        std::printf("  threads=%d: %s\n", threads, qUtf8Printable(host.lastError));
        return run;
    }
    pipeline.start();

    // The first block pays for allocation, the first touch of the history buffers and, with a GPU
    // installed, the device's allocation; timing it would report the setup as throughput.
    for (int i = 0; i < 2 && i < repeats; ++i) pipeline.process(blocks[std::size_t(i)]);
    pipeline.flush();

    pipeline.reset();
    pipeline.start();
    const auto started = std::chrono::steady_clock::now();
    for (int i = 0; i < repeats; ++i) pipeline.process(blocks[std::size_t(i)]);
    pipeline.flush();
    const auto finished = std::chrono::steady_clock::now();

    run.seconds = std::chrono::duration<double>(finished - started).count();
    run.described = pipeline.describe();
    return run;
}

QString hashOfNode(const QJsonObject& described, const QString& id) {
    for (const auto& value : described.value(QStringLiteral("nodeOrder")).toArray()) {
        const auto entry = value.toObject();
        if (entry.value(QStringLiteral("id")).toString() == id)
            return entry.value(QStringLiteral("hash")).toString();
    }
    return {};
}

double msOf(const QJsonObject& described, const QString& id) {
    for (const auto& value : described.value(QStringLiteral("nodeOrder")).toArray()) {
        const auto entry = value.toObject();
        if (entry.value(QStringLiteral("id")).toString() == id)
            return double(entry.value(QStringLiteral("ns")).toDouble()) / 1e6;
    }
    return 0.0;
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    // Unbuffered, because this is normally read while a run is still going or piped into a log.
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    int blockCount = 24;
    std::size_t samples = 262144;
    QList<int> threads{1, 2, 4};
    const auto args = app.arguments();
    bool carrierChain = false;
    bool decimateChain = false;
    QStringList positional;
    for (int i = 1; i < args.size(); ++i) {
        const QString arg = args.at(i);
        if (arg == QLatin1String("--carrier")) carrierChain = true;
        else if (arg == QLatin1String("--decimate")) decimateChain = true;
        else positional << arg;
    }
    if (positional.size() > 0) blockCount = std::max(1, positional.at(0).toInt());
    if (positional.size() > 1) samples = std::size_t(std::max(1024, positional.at(1).toInt()));
    if (positional.size() > 2) {
        threads.clear();
        for (int i = 2; i < positional.size(); ++i) threads.append(std::max(1, positional.at(i).toInt()));
    }

    auto& registry = nadir::PluginRegistry::instance();
    registry.setSearchPaths({QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("plugins"))});
    registry.scan();
    if (registry.stages().isEmpty()) {
        std::printf("no stages loaded; the dsp_stages plugin is missing beside this executable\n");
        return 2;
    }

    QString error;
    const char* chain = decimateChain ? kDecimateChain : (carrierChain ? kCarrierChain : kChain);
    auto spec = nadir::JsonPipelineSpec::fromJson(QByteArray(chain), QStringLiteral("bench"), &error);
    if (!spec) {
        std::printf("the built-in chain did not parse: %s\n", qUtf8Printable(error));
        return 2;
    }

    std::vector<nadir::sdk::SampleBlockPtr> blocks;
    blocks.reserve(std::size_t(blockCount));
    for (int i = 0; i < blockCount; ++i) blocks.push_back(makeBlock(samples, unsigned(i) * 2654435761u + 1u));

    const double megasamples = double(blockCount) * double(samples) / 1e6;
    const double mib = double(blockCount) * double(samples) * sizeof(std::complex<float>) / (1024.0 * 1024.0);
    std::printf("chain: %s\n", decimateChain ? "decimate: fir.decimate x4 -> slicer.bits"
                                : carrierChain ? "carrier: costas.bpsk -> slicer.bits (the loop alone)"
                                               : "fork: agc -> fir.rrc -> slicer, twice (two branches)");
    std::printf("load:  %d blocks x %zu samples = %.1f M samples (%.1f MiB), 4 samples per symbol\n\n",
                blockCount, samples, double(blockCount) * double(samples) / 1e6, mib);

    Run baseline;
    QJsonObject baselineDoc;
    bool first = true;
    for (int count : threads) {
        const Run run = runOnce(*spec, count, 2, blocks, blockCount);
        if (run.seconds <= 0.0) continue;
        const double blocksPerSecond = double(blockCount) / run.seconds;
        const double msPerBlock = run.seconds * 1000.0 / double(blockCount);
        std::printf("  threads=%-2d  %.3f s  %.2f blocks/s  %7.2f ms/block  %6.2f MS/s",
                    count, run.seconds, blocksPerSecond, msPerBlock,
                    megasamples / run.seconds);
        if (first) {
            baseline = run;
            baselineDoc = run.described;
            std::printf("  (baseline)\n");
            first = false;
        } else {
            std::printf("  %.2fx\n", baseline.seconds / run.seconds);
        }

        // Same bytes or the timing is not about the same work.
        bool same = true;
        QString line;
        for (const auto& value : run.described.value(QStringLiteral("nodeOrder")).toArray()) {
            const auto entry = value.toObject();
            const auto id = entry.value(QStringLiteral("id")).toString();
            if (hashOfNode(baselineDoc, id) != hashOfNode(run.described, id)) same = false;
            line += QStringLiteral("%1 %2 ms  ").arg(id).arg(msOf(run.described, id), 0, 'f', 1);
        }
        if (!same) std::printf("      !! a node produced different bytes than the baseline\n");
        std::printf("      whole run: %s\n", qUtf8Printable(line));
    }

    // The branch cost is the thing the scheduler can overlap, so it is stated rather than left to be
    // inferred from the per-node line above.
    std::printf("\n");
    if (!carrierChain && !decimateChain && !baselineDoc.isEmpty()) {
        const double perBlock = double(blockCount);
        const double branch = (msOf(baselineDoc, QStringLiteral("filter-a"))
                               + msOf(baselineDoc, QStringLiteral("hard"))) / perBlock;
        const double whole = msOf(baselineDoc, QStringLiteral("agc")) / perBlock + 2.0 * branch;
        std::printf("one branch costs %.1f ms of the %.1f ms block, so two branches running beside each\n"
                    "other would halve the block if the scheduler had nothing else to overlap.\n",
                    branch, whole);
    }
    return 0;
}
