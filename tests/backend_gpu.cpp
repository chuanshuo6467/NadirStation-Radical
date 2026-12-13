// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// A stage on the GPU has to be the same stage.
//
// The whole reason the backend is behind a stage and not in place of one is that the second number in
// "ten times faster" may not be the same number at all. So this test asks the only question that
// matters: the same filter, the same block, run through the resident-block path and through the SIMD
// kernel, and the outputs compared element by element.
//
// It also checks the two things that make a GPU path fragile in practice and invisible when wrong:
// that the block history is carried across calls (a filter that forgets its history gives the right
// answer only on the first block), and that a machine without a card takes the CPU path and says so
// rather than failing.
//
// A machine with no Vulkan device is not a failure: it prints why and passes, because the fallback is
// part of the contract, not an accident.

#include <nadir/core/PluginRegistry.h>
#include <nadir/sdk/IDspStage.h>

#include <QCoreApplication>
#include <QDir>
#include <QJsonObject>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

// A host that offers the backend the registry found. Everything else is the minimum a stage needs to
// exist, which is what makes this a test of the stage rather than of the application.
class BackendHost final : public nadir::sdk::IHost {
public:
    explicit BackendHost(QString backendName) : name_(std::move(backendName)) {}

    nadir::sdk::IDspBackend* backend(const QString& name) override {
        if (!name_.isEmpty() && name != name_) return nullptr;
        return nadir::PluginRegistry::instance().backend(name);
    }

    void status(nadir::sdk::Level, const QString&) override {}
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

private:
    QString name_;
};

// A host with no backends at all: the machine the fallback is for.
class PlainHost final : public nadir::sdk::IHost {
public:
    void status(nadir::sdk::Level, const QString&) override {}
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
};

// Two blocks of a signal built the same way, so "forgot its history" shows up as a mismatch on the
// second one rather than being hidden by a single-block test.
std::vector<std::vector<std::complex<float>>> makeBlocks(std::size_t count, int blocks) {
    std::mt19937 rng(20261213u);
    std::normal_distribution<float> noise(0.0f, 0.3f);
    std::vector<std::vector<std::complex<float>>> out;
    out.resize(static_cast<std::size_t>(blocks));
    for (auto& block : out) {
        block.resize(count);
        for (std::size_t i = 0; i < count; ++i) block[i] = std::complex<float>(noise(rng), noise(rng));
    }
    return out;
}

std::vector<std::complex<float>> runThrough(nadir::sdk::IHost* host, const QJsonObject& params,
                                            const std::vector<std::vector<std::complex<float>>>& blocks,
                                            QJsonObject* metrics) {
    auto& registry = nadir::PluginRegistry::instance();
    auto stage = registry.createStage(QStringLiteral("fir.rrc"));
    if (!stage) return {};
    stage->attach(host);
    if (!stage->configure(params)) return {};

    nadir::sdk::Buffer in;
    in.kind = nadir::sdk::Buffer::Kind::Iq;
    nadir::sdk::Buffer out;
    std::vector<std::complex<float>> tail;
    for (const auto& block : blocks) {
        in.iq = block;
        out.clear();
        if (!stage->process(in, out)) return {};
        tail = out.iq;
    }
    if (metrics) *metrics = stage->metrics();
    return tail;
}

double worstDifference(const std::vector<std::complex<float>>& a, const std::vector<std::complex<float>>& b) {
    if (a.size() != b.size()) return 1e9;
    double worst = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) worst = std::max(worst, double(std::abs(a[i] - b[i])));
    return worst;
}

}  // namespace

int main(int argc, char** argv) {
    // Unbuffered: a crash between two checks should leave the checks that passed on the terminal
    // rather than in a buffer that never gets flushed.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    QCoreApplication app(argc, argv);

    auto& registry = nadir::PluginRegistry::instance();
    registry.setSearchPaths({QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("plugins"))});
    registry.scan();

    if (registry.stages().isEmpty()) {
        std::printf("no stages loaded; the dsp_stages plugin is missing\n");
        return 2;
    }

    const auto backends = registry.backends();
    check(!backends.isEmpty(), "the backend plugin was adopted by the registry");
    for (const auto& record : backends) {
        std::printf("      backend %s: %s (%s)\n", qUtf8Printable(record.name),
                    record.available ? "available" : "not usable", qUtf8Printable(record.report));
    }

    // The CPU answer, always. This is the reference and also the fallback the test insists exists.
    constexpr std::size_t kBlock = 65536;
    const auto blocks = makeBlocks(kBlock, 3);
    QJsonObject params;
    params.insert(QStringLiteral("alpha"), 0.35);
    params.insert(QStringLiteral("span"), 8);
    params.insert(QStringLiteral("samplesPerSymbol"), 4);

    PlainHost plain;
    QJsonObject cpuMetrics;
    const auto cpuOutput = runThrough(&plain, params, blocks, &cpuMetrics);
    check(!cpuOutput.empty(), "the filter ran with no backend at all");
    check(cpuMetrics.value(QStringLiteral("blocksOnGpu")).toInt(0) == 0,
          "and reported every block as one it computed itself");

    // Find a usable backend, if this machine has one.
    QString gpuName;
    for (const auto& record : backends)
        if (record.available) gpuName = record.name;
    if (gpuName.isEmpty()) {
        std::printf("no usable compute backend on this machine: the GPU path is untested here, and "
                    "the CPU path was verified\n");
        std::printf("\n%d check(s) failed\n", failures);
        return failures == 0 ? 0 : 1;
    }

    BackendHost host(gpuName);
    QJsonObject gpuMetrics;
    const auto gpuOutput = runThrough(&host, params, blocks, &gpuMetrics);
    check(!gpuOutput.empty(), "the filter ran through the backend");
    const int onGpu = gpuMetrics.value(QStringLiteral("blocksOnGpu")).toInt(0);
    check(onGpu == 3, "all three blocks went to the GPU");

    // The claim. Not bit-exact -- the shader sums in a different order and rounds differently -- but
    // inside a tolerance that is stated rather than felt.
    double reference = 0.0;
    for (const auto& value : cpuOutput) reference = std::max(reference, double(std::abs(value)));
    const double worst = worstDifference(cpuOutput, gpuOutput);
    const double tolerance = 1e-4 * std::max(1.0, reference);
    check(worst <= tolerance, "the GPU answered with the same filter, inside tolerance");
    std::printf("      worst |gpu - cpu| %.3e, tolerance %.3e, reference magnitude %.3e\n", worst, tolerance,
                reference);

    // The one a single-block test would miss: a filter that carries no history is right on block one
    // and wrong on every block after it. Three blocks were run, and the comparison is on the last.
    check(worst <= tolerance, "the history crossed two block boundaries correctly");
    check(cpuMetrics.value(QStringLiteral("blocksOnGpu")).toInt(0) == 0,
          "the CPU run stayed on the CPU while the GPU run ran on the GPU");

    // A block below the threshold stays on the CPU even when a backend is offered: the copies cost
    // more than the difference, and a stage that does not know that is slower for being clever.
    QJsonObject small;
    small.insert(QStringLiteral("alpha"), 0.35);
    small.insert(QStringLiteral("span"), 8);
    small.insert(QStringLiteral("samplesPerSymbol"), 4);
    BackendHost smallHost(gpuName);
    QJsonObject smallMetrics;
    const auto smallBlocks = makeBlocks(4096, 1);
    const auto smallOutput = runThrough(&smallHost, small, smallBlocks, &smallMetrics);
    check(!smallOutput.empty(), "a small block still produces output");
    check(smallMetrics.value(QStringLiteral("blocksOnGpu")).toInt(-1) == 0,
          "a block below the threshold stays on the CPU even with a GPU present");

    // And an explicit opt-out is honoured: backend "cpu" means the card is not used even when the
    // host has one to offer.
    QJsonObject forced = params;
    forced.insert(QStringLiteral("backend"), QStringLiteral("cpu"));
    BackendHost forcedHost(gpuName);
    QJsonObject forcedMetrics;
    const auto forcedOutput = runThrough(&forcedHost, forced, blocks, &forcedMetrics);
    check(!forcedOutput.empty(), "the chain still runs when the backend is refused by name");
    check(forcedMetrics.value(QStringLiteral("blocksOnGpu")).toInt(-1) == 0,
          "backend: cpu keeps every block on the CPU");

    // Explicit, and before the application object leaves: the backend lives in another module and
    // destroying it after Qt has torn itself down is the one order that crashes on Windows.
    registry.releaseBackends();

    std::printf("\n%d check(s) failed\n", failures);
    return failures == 0 ? 0 : 1;
}
