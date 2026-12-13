// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// What the build can load, and what one of its inputs does when asked to run.
//
//   NadirStation_InputProbe                      list the plugins and their entries
//   NadirStation_InputProbe rtlsdr 100.0e6 2.4e6 3    open, run for three seconds, report
//
// This exists so "a new SDR is a new DLL" can be checked without the window: it loads the same
// directory the application loads, opens the same driver through the same interface, and measures
// the blocks that come back -- count, level and where the peak sits in the spectrum.

#include "pluginregistry.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QThread>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <vector>

namespace {

struct Statistics {
    std::mutex mutex;
    quint64 blocks = 0;
    quint64 samples = 0;
    double power = 0.0;          // mean |x|^2
    double peak = -1.0e30;       // largest sample magnitude seen
    std::vector<float> lastSpectrum;
    double spectrumRate = 0.0;
};

void printReceivers() {
    const auto& registry = nadirstation::PluginRegistry::instance();
    std::printf("%d plugin(s) loaded, %zu receiver(s)\n", registry.loadedPlugins(),
                size_t(registry.receivers().size()));
    for (const auto& info : registry.receivers()) {
        const auto& c = info.caps;
        std::printf("  %-10s order=%-3d %-32s", info.id.toUtf8().constData(), info.order,
                    info.name.toUtf8().constData());
        if (c.file) std::printf(" file");
        if (c.usb) std::printf(" usb");
        if (c.network) std::printf(" network");
        if (c.gain) std::printf(" gain");
        if (c.biasTee) std::printf(" biasTee");
        if (c.reportsSpectrum) std::printf(" spectrum");
        if (c.minSampleRate > 0.0 || c.maxSampleRate > 0.0)
            std::printf(" rate=%.3g..%.3g", c.minSampleRate, c.maxSampleRate);
        const auto fields = registry.receiverFields(info.id);
        std::printf(" fields=%zu\n", size_t(fields.size()));
        for (const auto& field : fields)
            std::printf("      - %-14s %s\n", field.key.toUtf8().constData(),
                        field.label.toUtf8().constData());
    }
    for (const auto& error : registry.errors())
        std::printf("  ! %s\n", error.toUtf8().constData());
}

int runOne(const QString& id, double frequencyHz, double sampleRate, int seconds) {
    auto& registry = nadirstation::PluginRegistry::instance();
    auto handle = registry.create(id);
    if (!handle) {
        std::printf("no receiver \"%s\" in this build\n", id.toUtf8().constData());
        return 2;
    }

    Statistics stats;
    nadir::sdk::IReceiver::Callbacks callbacks;
    // The driver calls these on its capture thread; the probe only accumulates under a lock.
    callbacks.samples = [&stats](const nadir::sdk::SampleBlockPtr& block) {
        std::lock_guard lock(stats.mutex);
        ++stats.blocks;
        stats.samples += block->size();
        for (const auto& sample : *block) {
            const double magnitude = std::norm(sample);
            stats.power += magnitude;
            stats.peak = std::max(stats.peak, magnitude);
        }
    };
    callbacks.spectrum = [&stats](const std::vector<float>& db, double rate) {
        std::lock_guard lock(stats.mutex);
        stats.lastSpectrum = db;
        stats.spectrumRate = rate;
    };
    callbacks.status = [](const QString& text) {
        std::printf("  status: %s\n", text.toUtf8().constData());
    };
    handle.receiver->setCallbacks(callbacks);

    nadir::sdk::ReceiverRequest request;
    request.frequencyHz = frequencyHz;
    request.sampleRate = sampleRate;
    request.gainDb = 35.0;
    if (!handle.receiver->open(request) || !handle.receiver->start()) {
        std::printf("did not start\n");
        registry.destroy(handle);
        return 3;
    }
    std::printf("running \"%s\" at %.3f MHz, %.3f MS/s; measuring for %d s\n",
                handle.receiver->sourceLabel().toUtf8().constData(), frequencyHz / 1e6,
                sampleRate / 1e6, seconds);

    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < qint64(seconds) * 1000) {
        QCoreApplication::processEvents();
        QThread::msleep(50);
    }
    handle.receiver->stop();

    std::lock_guard lock(stats.mutex);
    const double mean = stats.samples > 0 ? stats.power / double(stats.samples) : 0.0;
    std::printf("blocks=%llu samples=%llu  mean|X|^2=%.6f (%.2f dBFS)  peak=%.3f\n",
                (unsigned long long)stats.blocks, (unsigned long long)stats.samples, mean,
                10.0 * std::log10(std::max(mean, 1e-12)), std::sqrt(std::max(stats.peak, 0.0)));
    if (!stats.lastSpectrum.empty()) {
        std::size_t at = 0;
        for (std::size_t i = 1; i < stats.lastSpectrum.size(); ++i)
            if (stats.lastSpectrum[i] > stats.lastSpectrum[at]) at = i;
        const double binHz = stats.spectrumRate / double(stats.lastSpectrum.size());
        std::printf("spectrum: %zu bins at %.0f Hz; peak %.1f dB at %+.2f MHz\n",
                    stats.lastSpectrum.size(), binHz, stats.lastSpectrum[at],
                    (double(at) - double(stats.lastSpectrum.size()) / 2.0) * binHz / 1e6);
    }
    registry.destroy(handle);
    return stats.blocks > 0 ? 0 : 4;
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    nadirstation::PluginRegistry::instance().scan();

    if (argc < 2) {
        printReceivers();
        return 0;
    }

    const QString id = QString::fromLocal8Bit(argv[1]);
    const double frequency = argc > 2 ? QString::fromLocal8Bit(argv[2]).toDouble() : 100.0e6;
    const double rate = argc > 3 ? QString::fromLocal8Bit(argv[3]).toDouble() : 2.4e6;
    const int seconds = argc > 4 ? QString::fromLocal8Bit(argv[4]).toInt() : 3;
    return runOne(id, frequency, rate, seconds);
}
