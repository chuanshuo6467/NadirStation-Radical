// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// Is the GPU path real, and is it faster?
//
//   NadirStation_VulkanProbe                  report the device, run the round trip, measure
//   NadirStation_VulkanProbe 1048576          the same over a one-megasample block
//
// What this checks, in the order that matters:
//
//   the plugin loads and finds a device          (or says why not, and exits 2)
//   the kernel agrees with the scalar reference  (max error, and where it occurs)
//   the round trip survives being repeated       (the ping-pong buffers swap correctly, because a
//                                                 second pass reads what the first one wrote)
//   what it costs per sample at several sizes    (upload, compute, download, and the ratio)
//
// The last one is the reason the tool exists. "The GPU is faster" is a claim; 24 ns/sample against
// 88 on the same filter is a measurement, and the block size at which it stops being true is the
// number a chain runner needs in order to decide when to use it.

#include <nadir/sdk/IBackend.h>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QPluginLoader>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

namespace {

using Complex = std::complex<float>;

// The reference the shader is compared against: the same sum, same order, no history. Written the
// obvious way on purpose -- if this and the shader disagree, the shader is what is wrong.
void scalarFir(const Complex* samples, std::size_t count, const float* taps, std::size_t tapCount,
               Complex* out) {
    for (std::size_t i = 0; i < count; ++i) {
        Complex acc{0.0f, 0.0f};
        const std::size_t last = std::min(i + 1, tapCount);
        for (std::size_t k = 0; k < last; ++k) acc += samples[i - k] * taps[k];
        out[i] = acc;
    }
}

std::vector<float> makeTaps(int count, double alpha) {
    // A raised cosine, so the taps are the shape a matched filter actually has rather than noise.
    std::vector<float> taps;
    taps.resize(static_cast<std::size_t>(count));
    const double mid = (count - 1) / 2.0;
    double sum = 0.0;
    for (int i = 0; i < count; ++i) {
        const double t = (i - mid) / 4.0;
        double value = 0.0;
        if (std::abs(t) < 1e-9) {
            value = 1.0;
        } else {
            const double num = std::sin(3.14159265358979 * t) * std::cos(3.14159265358979 * alpha * t);
            const double den = 3.14159265358979 * t * (1.0 - std::pow(2.0 * alpha * t, 2.0));
            value = std::abs(den) < 1e-12 ? 0.0 : num / den;
        }
        taps[std::size_t(i)] = float(value);
        sum += value;
    }
    for (auto& tap : taps) tap = float(tap / sum);
    return taps;
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);

    std::size_t count = 65536;
    if (argc > 1) {
        const long long requested = QByteArray(argv[1]).toLongLong();
        if (requested > 0) count = std::size_t(requested);
    }

    const QDir appDir(QCoreApplication::applicationDirPath());
    const QString path = appDir.filePath(QStringLiteral("plugins/backend_vulkan.dll"));
    if (!QFileInfo::exists(path)) {
        std::printf("no backend at %s -- build the backend_vulkan target\n", qUtf8Printable(path));
        return 2;
    }

    QPluginLoader loader(path);
    QObject* instance = loader.instance();
    if (!instance) {
        std::printf("the backend did not load: %s\n", qUtf8Printable(loader.errorString()));
        return 2;
    }
    auto* plugin = qobject_cast<nadir::sdk::IBackendPlugin*>(instance);
    if (!plugin) {
        std::printf("that file is not a NADIR Station backend\n");
        return 2;
    }
    if (plugin->abiVersion() != nadir::sdk::kAbiVersion) {
        std::printf("the backend speaks ABI %d, this build speaks %d\n", plugin->abiVersion(),
                    nadir::sdk::kAbiVersion);
        return 2;
    }

    nadir::sdk::IDspBackend* backend = plugin->createBackend();
    std::printf("backend: %s\n", qUtf8Printable(backend->report()));
    if (!backend->available()) {
        std::printf("not usable on this machine: %s\n", qUtf8Printable(backend->report()));
        plugin->destroyBackend(backend);
        return 2;
    }

    // A signal, so a wrong answer is visible as a wrong number rather than as zeros comparing equal.
    std::mt19937 rng(20261213);
    std::normal_distribution<float> noise(0.0f, 1.0f);
    std::vector<Complex> samples(count);
    for (auto& value : samples) value = Complex(noise(rng), noise(rng));

    const auto taps = makeTaps(161, 0.35);
    std::vector<Complex> reference(count);
    scalarFir(samples.data(), count, taps.data(), taps.size(), reference.data());

    nadir::sdk::DeviceBlock block;
    QElapsedTimer timer;
    timer.start();
    if (!backend->upload(samples.data(), count, &block)) {
        std::printf("upload failed\n");
        plugin->destroyBackend(backend);
        return 1;
    }
    const double uploadMs = double(timer.nsecsElapsed()) / 1e6;

    timer.restart();
    if (!backend->firComplex(&block, taps.data(), taps.size())) {
        std::printf("the kernel refused the block\n");
        backend->release(&block);
        plugin->destroyBackend(backend);
        return 1;
    }
    const double firstMs = double(timer.nsecsElapsed()) / 1e6;

    std::vector<Complex> result(count);
    timer.restart();
    if (!backend->download(block, result.data())) {
        std::printf("download failed\n");
        backend->release(&block);
        plugin->destroyBackend(backend);
        return 1;
    }
    const double downloadMs = double(timer.nsecsElapsed()) / 1e6;

    double worst = 0.0;
    std::size_t worstAt = 0;
    double magnitude = 0.0;
    for (std::size_t i = 0; i < count; ++i) {
        const double error = std::abs(result[i] - reference[i]);
        if (error > worst) {
            worst = error;
            worstAt = i;
        }
        magnitude = std::max(magnitude, double(std::abs(reference[i])));
    }

    std::printf("block %zu samples, %zu taps\n", count, taps.size());
    std::printf("  upload %.2f ms, first dispatch %.2f ms, download %.2f ms\n", uploadMs, firstMs, downloadMs);
    std::printf("  max |error| %.3e at %zu (reference magnitude %.3e) -> %s\n", worst, worstAt, magnitude,
                worst <= 1e-4 * std::max(1.0, magnitude) ? "within tolerance" : "OUT OF TOLERANCE");

    // A second pass reads what the first one wrote. If the buffers were not swapped, this is where a
    // filter that looked right once starts returning the previous block's answer.
    timer.restart();
    const bool again = backend->firComplex(&block, taps.data(), taps.size());
    const double secondMs = double(timer.nsecsElapsed()) / 1e6;
    std::vector<Complex> twice(count);
    backend->download(block, twice.data());
    std::vector<Complex> doubled(count);
    scalarFir(reference.data(), count, taps.data(), taps.size(), doubled.data());
    double worstTwice = 0.0;
    for (std::size_t i = 0; i < count; ++i) worstTwice = std::max(worstTwice, double(std::abs(twice[i] - doubled[i])));
    std::printf("  second dispatch %.2f ms, chained error %.3e -> %s\n", secondMs, worstTwice,
                (again && worstTwice <= 1e-4 * std::max(1.0, magnitude)) ? "the swap is correct"
                                                                          : "THE SWAP IS WRONG");

    // Sustained: what a node actually pays per block, which is a copy in, the kernel, and a copy out.
    // The first block pays the allocation; every block after it should not, and the two numbers are
    // reported apart because confusing them is how a GPU path gets called slow for the wrong reason.
    constexpr int kRounds = 10;
    QElapsedTimer sustained;
    sustained.start();
    for (int i = 0; i < kRounds; ++i) backend->firComplex(&block, taps.data(), taps.size());
    const double perRound = double(sustained.nsecsElapsed()) / 1e6 / kRounds;

    QElapsedTimer steadyUpload;
    steadyUpload.start();
    for (int i = 0; i < kRounds; ++i) backend->upload(samples.data(), count, &block);
    const double uploadSteady = double(steadyUpload.nsecsElapsed()) / 1e6 / kRounds;

    QElapsedTimer steadyDownload;
    steadyDownload.start();
    for (int i = 0; i < kRounds; ++i) backend->download(block, result.data());
    const double downloadSteady = double(steadyDownload.nsecsElapsed()) / 1e6 / kRounds;

    QElapsedTimer cpuTimer;
    cpuTimer.start();
    for (int i = 0; i < kRounds; ++i) scalarFir(samples.data(), count, taps.data(), taps.size(), reference.data());
    const double cpuPerRound = double(cpuTimer.nsecsElapsed()) / 1e6 / kRounds;

    const double gpuNs = perRound * 1e6 / double(count);
    const double cpuNs = cpuPerRound * 1e6 / double(count);
    std::printf("  sustained: gpu %.2f ms/block (%.2f ns/sample), scalar %.2f ms/block (%.2f ns/sample)\n",
                perRound, gpuNs, cpuPerRound, cpuNs);
    // A control for the download figure: the same number of bytes copied between two ordinary
    // buffers on this machine, so "4 ms" can be attributed to the transfer rather than guessed at.
    std::vector<Complex> controlSource(count, Complex(0.5f, 0.5f));
    std::vector<Complex> controlTarget(count);
    QElapsedTimer control;
    control.start();
    for (int i = 0; i < kRounds; ++i)
        std::memcpy(controlTarget.data(), controlSource.data(), count * sizeof(Complex));
    const double controlMs = double(control.nsecsElapsed()) / 1e6 / kRounds;
    std::printf("  control: memcpy of the same %zu bytes in host memory takes %.3f ms\n",
                count * sizeof(Complex), controlMs);

    const double nodeMs = uploadSteady + perRound + downloadSteady;
    std::printf("  per block, steady: copy in %.2f ms + kernel %.2f ms + copy out %.2f ms = %.2f ms "
                "against %.2f ms on the CPU -> %.2fx for the node\n",
                uploadSteady, perRound, downloadSteady, nodeMs, cpuPerRound,
                cpuPerRound / std::max(nodeMs, 1e-9));
    if (nodeMs >= cpuPerRound)
        std::printf("  at this block size the GPU is not worth it: the copies cost more than the sum saved.\n");

    backend->release(&block);
    plugin->destroyBackend(backend);
    loader.unload();

    const bool ok = worst <= 1e-4 * std::max(1.0, magnitude)
                    && again && worstTwice <= 1e-4 * std::max(1.0, magnitude);
    return ok ? 0 : 1;
}
