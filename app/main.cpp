// NADIR Station - meteorological satellite reception and processing
// Copyright (C) 2026 AGcov (BI2QYN)
//
// This program is free software: you can redistribute it and/or modify it under the terms of the
// GNU Affero General Public License as published by the Free Software Foundation, either version 3
// of the License, or (at your option) any later version.
//
// This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without
// even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
// Affero General Public License for more details: <https://www.gnu.org/licenses/>.

#include <nadir/core/I18n.h>
#include "mainwindow.h"
#include <QApplication>
#include <nadir/core/Settings.h>

#include <QSettings>
#include <nadir/core/PluginRegistry.h>
#include <QFont>
#include <QStringList>
#include "runtime_logger.h"
#include "uitheme.h"
#include "loadingsplash.h"
#include <QDir>
#include <QTimer>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <vector>

#include <nadir/simd/Kernels.h>
#include <QPixmap>
#include <algorithm>
#include <QIcon>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QImage>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
// The window icon, from the IDI_ICON1 resource the executable carries (resources/icon), in the
// sizes Windows uses for the title bar, taskbar and Alt-Tab.
QIcon applicationIcon() {
    QIcon icon;
#ifdef Q_OS_WIN
    for (int size : {16, 24, 32, 48, 64, 128, 256}) {
        HICON h = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), L"IDI_ICON1", IMAGE_ICON, size, size, 0));
        if (!h) continue;
        const QImage image = QImage::fromHICON(h);
        DestroyIcon(h);
        if (!image.isNull()) icon.addPixmap(QPixmap::fromImage(image));
    }
#endif
    return icon;
}
}  // namespace

namespace {

// Options are read before Qt exists, because two of them change what gets loaded and where settings
// come from -- and both have to be decided before the first of either happens.
struct CommandLine {
    bool safeMode = false;
    bool noPlugins = false;
    bool listPlugins = false;
    bool version = false;
    bool help = false;
    bool bench = false;
};

CommandLine parseCommandLine(int argc, char** argv) {
    CommandLine options;
    for (int i = 1; i < argc; ++i) {
        const auto arg = QString::fromLocal8Bit(argv[i]);
        if (arg == QLatin1String("--safe-mode")) options.safeMode = true;
        else if (arg == QLatin1String("--no-plugins")) options.noPlugins = true;
        else if (arg == QLatin1String("--list-plugins")) options.listPlugins = true;
        else if (arg == QLatin1String("--bench")) options.bench = true;
        else if (arg == QLatin1String("--version") || arg == QLatin1String("-V")) options.version = true;
        else if (arg == QLatin1String("--help") || arg == QLatin1String("-h")) options.help = true;
    }
    // Safe mode is "start as if freshly installed": no plugins, and a configuration that is thrown away
    // afterwards. The question it exists to answer is whether the plugins or the settings are the cause,
    // so it has to exclude both and leave the operator's files untouched.
    if (options.safeMode) options.noPlugins = true;
    return options;
}

const char* const kUsage =
    "NADIR Station -- meteorological satellite reception and processing\n"
    "\n"
    "Usage: NADIR_Station [options]\n"
    "\n"
    "  --list-plugins        list the plugins found -- ABI, hash, what they provide -- then exit\n"
    "  --bench               measure the DSP kernels at each SIMD level this CPU has, then exit\n"
    "  --no-plugins          start without loading any plugin\n"
    "  --safe-mode           --no-plugins plus a throwaway configuration; your settings are not read\n"
    "  --version, -V         print the version and the toolchain this binary was built with\n"
    "  --help, -h            this text\n"
    "\n"
    "With no option the application starts normally.\n";

// What the acceleration buys on this machine, measured rather than asserted: the same kernel at every
// level this CPU has, the error against the scalar definition, and the mixer for scale. A level the CPU
// does not have is reported as absent rather than silently skipped, because the absence is the answer
// to "why is it slow on my laptop".
int runBench() {
    using clock = std::chrono::steady_clock;
    constexpr std::size_t kTaps = 161;
    constexpr std::size_t kBlock = 65536;

    std::vector<std::complex<float>> x(kBlock), out(kBlock), reference(kBlock);
    std::vector<float> taps(kTaps);
    std::vector<std::complex<float>> state(kTaps - 1, std::complex<float>{0.0f, 0.0f});

    // A signal with structure and a raised-cosine-ish tap set: numbers like the real thing, not a flat
    // array the branch predictor can learn.
    for (std::size_t i = 0; i < kBlock; ++i) {
        const auto phase = 0.017f * static_cast<float>(i);
        x[i] = {std::cos(phase) + 0.1f * std::sin(0.31f * phase),
                std::sin(phase) - 0.1f * std::cos(0.07f * phase)};
    }
    const auto middle = 0.5 * static_cast<double>(kTaps - 1);
    for (std::size_t k = 0; k < kTaps; ++k) {
        const auto t = (static_cast<double>(k) - middle) / middle;
        taps[k] = static_cast<float>(std::sin(3.14159265358979 * t) / (3.14159265358979 * t + 1e-12));
    }

    nadir::simd::selectByName("scalar");
    std::fill(state.begin(), state.end(), std::complex<float>{0.0f, 0.0f});
    nadir::simd::firComplex(x.data(), kBlock, taps.data(), kTaps, reference.data(), state.data());

    struct Row {
        const char* name;
        bool measured;
        double ns;
        double speedup;
        double error;
    };
    std::vector<Row> rows;
    double scalarNs = 0.0;

    for (const char* name : {"scalar", "sse2", "avx2", "avx512", "neon"}) {
        const auto level = nadir::simd::selectByName(name);
        if (std::strcmp(nadir::simd::levelName(level), name) != 0) {
            rows.push_back({name, false, 0.0, 0.0, 0.0});
            continue;
        }
        std::fill(state.begin(), state.end(), std::complex<float>{0.0f, 0.0f});
        nadir::simd::firComplex(x.data(), kBlock, taps.data(), kTaps, out.data(), state.data());
        double error = 0.0;
        for (std::size_t i = 0; i < kBlock; ++i)
            error = std::max<double>(error, std::abs(out[i] - reference[i]));

        const auto start = clock::now();
        std::size_t blocks = 0;
        while (std::chrono::duration<double>(clock::now() - start).count() < 0.20) {
            nadir::simd::firComplex(x.data(), kBlock, taps.data(), kTaps, out.data(), state.data());
            ++blocks;
        }
        const auto seconds = std::chrono::duration<double>(clock::now() - start).count();
        const auto ns = seconds * 1e9 / static_cast<double>(blocks * kBlock);
        if (std::strcmp(name, "scalar") == 0) scalarNs = ns;
        rows.push_back({name, true, ns, scalarNs > 0.0 ? scalarNs / ns : 0.0, error});
    }

    std::printf("complex FIR, %zu taps, %zu-sample blocks, 20 ms per measurement\n\n", kTaps, kBlock);
    std::printf("  %-8s %12s %11s %13s\n", "level", "ns/sample", "vs scalar", "max error");
    for (const auto& row : rows) {
        if (!row.measured) {
            std::printf("  %-8s %12s\n", row.name, "not on this CPU");
            continue;
        }
        std::printf("  %-8s %12.3f %10.2fx %13.2e\n", row.name, row.ns, row.speedup, row.error);
    }

    // The mixer stays scalar for now; measuring it here keeps the claim honest about which parts of the
    // chain the levels actually cover.
    {
        std::vector<std::complex<float>> shifted(kBlock);
        float phase = 0.0f;
        const auto start = clock::now();
        std::size_t blocks = 0;
        while (std::chrono::duration<double>(clock::now() - start).count() < 0.10) {
            nadir::simd::mixer(x.data(), kBlock, shifted.data(), 0.0013f, phase);
            ++blocks;
        }
        const auto seconds = std::chrono::duration<double>(clock::now() - start).count();
        std::printf("\n  mixer   %12.3f %10s %13s\n",
                    seconds * 1e9 / static_cast<double>(blocks * kBlock), "-", "scalar only, for now");
    }

    std::printf("\nlevel override: NADIR_SIMD=scalar|sse2|avx2|avx512|neon, or perf/simd in the settings\n");
    std::printf("backend: cpu in this slice -- vulkan needs the buffer resident first, which is the next one\n");
    return 0;
}

// The three answers a support thread asks for before anything else: what it loaded, from where, and
// which settings file it is reading.
int runInfoCommand(const CommandLine& options, int argc, char** argv) {    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName("NADIR_Station");
    QCoreApplication::setOrganizationName("NADIR");
    QCoreApplication::setApplicationVersion(QStringLiteral(NADIRSTATION_VERSION));

    if (options.help) {
        std::printf("%s", kUsage);
        return 0;
    }
    if (options.version) {
        std::printf("NADIR Station %s\nQt %s (built against %s)\n", NADIRSTATION_VERSION, qVersion(), QT_VERSION_STR);
        return 0;
    }

    auto& registry = nadir::PluginRegistry::instance();
    registry.scan();
    const auto plugins = registry.loadedPlugins();
    std::printf("%d plugin(s) from %s\n\n", static_cast<int>(plugins.size()),
                qPrintable(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("plugins"))));
    for (const auto& plugin : plugins) {
        std::printf("  %-30s abi %-2d %s  %s\n", qPrintable(plugin.fileName), plugin.abi,
                    qPrintable(plugin.sha256.left(16)),
                    plugin.verified ? "manifest ok" : "NO MANIFEST");
        if (!plugin.capabilities.isEmpty())
            std::printf("  %-30s touches: %s\n", "", qPrintable(plugin.capabilities.join(QStringLiteral(", "))));
        // What a plugin provides is the long part, so it is wrapped rather than left to the terminal.
        QString line;
        for (const auto& item : plugin.provides) {
            if (!line.isEmpty() && line.size() + item.size() > 92) {
                std::printf("  %-30s %s\n", "", qPrintable(line));
                line.clear();
            }
            if (!line.isEmpty()) line.append(QStringLiteral(", "));
            line.append(item);
        }
        if (!line.isEmpty()) std::printf("  %-30s %s\n", "", qPrintable(line));
    }
    for (const auto& error : registry.loadErrors())
        std::printf("not loaded: %s\n", qPrintable(error));

    // Backends are listed apart from plugins because they answer a different question: not "what can
    // this chain do" but "what hardware is this machine going to use, and if not, why not".
    const auto backends = registry.backends();
    if (backends.isEmpty()) {
        std::printf("\ncompute backends: none installed (the CPU path is the whole path)\n");
    } else {
        std::printf("\ncompute backends:\n");
        for (const auto& backend : backends)
            std::printf("  %-12s %-12s %s\n", qPrintable(backend.name),
                        backend.available ? "available" : "not usable", qPrintable(backend.report));
    }

    std::printf("\nsettings: %s%s\n", qPrintable(nadir::settingsLocation()),
                nadir::safeMode() ? "  (safe mode: nothing here is loaded or saved)" : "");
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
#ifdef Q_OS_WIN
    // Before anything loads a library. The directory the process was started from is the one place an
    // unrelated DLL can come from, and it used to be searched before the system directory; removing it
    // leaves a plugin's own dependencies resolving normally while a stray copy in the working directory
    // is no longer picked up. The stronger form (LOAD_LIBRARY_SEARCH_DEFAULT_DIRS, which also drops
    // PATH) belongs with packaging, once the Qt runtime is guaranteed to sit beside the executable.
    SetDllDirectoryW(L"");
#endif

    const auto options = parseCommandLine(argc, argv);
    nadir::useSafeMode(options.safeMode);
    if (options.bench) return runBench();
    if (options.help || options.version || options.listPlugins) return runInfoCommand(options, argc, argv);

    QApplication app(argc, argv);
    nadirstation::log::init();
    nadirstation::log::installCrashHandlers();
    nadirstation::log::startWatchdog();
    nadirstation::log::write(QStringLiteral("Application started"));
    QApplication::setApplicationName("NADIR_Station");
    QApplication::setOrganizationName("NADIR");
    QApplication::setApplicationVersion(QStringLiteral(NADIRSTATION_VERSION));

    // Interface text comes from lang/<code>.json; the language is a setting, so it survives a
    // restart and switching it never needs a rebuild (docs/LANGUAGES.md).
    {
        const QDir langDir(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("lang")));
        const QSettings& settings = nadir::settings();
        nadir::I18n::instance().load(settings.value(QStringLiteral("ui/language"), QStringLiteral("en")).toString(),
                                     langDir.absolutePath());
    }

    // Inputs, pipelines and algorithms are plugins under <exe>/plugins. A missing one is reported,
    // not fatal: the rest of the chain still runs. --no-plugins skips the scan entirely, which is the
    // one-line answer to "is a plugin responsible for this?".
    if (options.noPlugins) {
        nadirstation::log::write(nadir::safeMode()
                                     ? QStringLiteral("Safe mode: no plugins, configuration is a throwaway file")
                                     : QStringLiteral("Plugins disabled by --no-plugins"));
    } else {
        auto& registry = nadir::PluginRegistry::instance();
        registry.scan();
        nadirstation::log::write(QStringLiteral("Plugins: %1 receivers, %2 pipelines, %3 stages")
            .arg(registry.receivers().size()).arg(registry.pipelines().size()).arg(registry.stages().size()));
        for (const auto& error : registry.loadErrors())
            nadirstation::log::write(QStringLiteral("Plugin not loaded: %1").arg(error));
        // A plugin is a program: one line per file, with the hash that identifies it and whether it
        // came with a manifest that agreed with this build. The list is what a support bundle quotes
        // and what a user compares against a published index.
        for (const auto& plugin : registry.loadedPlugins()) {
            nadirstation::log::write(QStringLiteral("Plugin %1  abi=%2  %3  sha256=%4")
                .arg(plugin.fileName,
                     plugin.abi >= 0 ? QString::number(plugin.abi) : QStringLiteral("-"),
                     plugin.verified ? QStringLiteral("manifest ok") : QStringLiteral("no manifest"),
                     plugin.sha256.left(16)));
        }
        // Which compute device this run will use, or the reason it will not: the answer belongs in
        // the log before the first block, not in a support thread after a chain runs slowly.
        for (const auto& backend : registry.backends()) {
            nadirstation::log::write(QStringLiteral("Backend %1: %2 -- %3")
                .arg(backend.name,
                     backend.available ? QStringLiteral("available") : QStringLiteral("not usable"),
                     backend.report));
        }
    }

    nadirstation::ui::apply(app);
    if (const QIcon icon = applicationIcon(); !icon.isNull()) QApplication::setWindowIcon(icon);

    // Loading animation while the pages are built (skipped for the batch / snapshot modes).
    const bool batch = app.arguments().contains(QStringLiteral("--snapshot"))
                    || app.arguments().contains(QStringLiteral("--ggak-png"))
                    || app.arguments().contains(QStringLiteral("--space-weather-png"));
    LoadingSplash* splash = batch ? nullptr : new LoadingSplash;
    if (splash) {
        splash->show();
        splash->step(QStringLiteral("Starting…"), 0.03);
        MainWindow::startupProgress = [splash](const QString& text, double f) { splash->step(text, f); };
    }
    MainWindow w;
    MainWindow::startupProgress = nullptr;
    w.show();
    if (splash) splash->finish(&w);
    const QStringList args = app.arguments();
    const int satArg = args.indexOf(QStringLiteral("--satellite"));
    if (satArg >= 0 && satArg + 1 < args.size())
        w.selectSatelliteByName(args.at(satArg + 1));
    const int pipelineArg = args.indexOf(QStringLiteral("--pipeline"));
    if (pipelineArg >= 0 && pipelineArg + 1 < args.size())
        w.setPipelineOverride(args.at(pipelineArg + 1));
    // Workers for a JSON chain. A graph with independent branches runs them beside each other and
    // overlaps the next block; a linear chain gains less but still overlaps its nodes. Off unless
    // asked, because the measurements that say what it buys are per chain.
    const int threadsArg = args.indexOf(QStringLiteral("--threads"));
    if (threadsArg >= 0 && threadsArg + 1 < args.size())
        w.setChainThreads(args.at(threadsArg + 1).toInt());
    const int wavArg = args.indexOf(QStringLiteral("--decode-wav"));
    if (wavArg >= 0 && wavArg + 1 < args.size())
        w.runWavFileForDiagnosis(args.at(wavArg + 1), satArg < 0);   // an explicit --satellite wins
    // Developer aid: --globe-lead N shows the Globe page's N-step (N x 10 min) AI forecast.
    const int leadArg = args.indexOf(QStringLiteral("--globe-lead"));
    if (leadArg >= 0 && leadArg + 1 < args.size())
        w.setGlobeLead(args.at(leadArg + 1).toInt());
    // Developer aid: --globe-query LAT LON marks and queries a point on the Globe page.
    const int queryArg = args.indexOf(QStringLiteral("--globe-query"));
    if (queryArg >= 0 && queryArg + 2 < args.size())
        w.setGlobeQuery(args.at(queryArg + 1).toDouble(), args.at(queryArg + 2).toDouble());
    // Developer aid: --globe-image NAME shows the scanned image whose path ends with NAME.
    const int imageArg = args.indexOf(QStringLiteral("--globe-image"));
    if (imageArg >= 0 && imageArg + 1 < args.size())
        w.setGlobeImage(args.at(imageArg + 1));
    const int pageArg = args.indexOf(QStringLiteral("--page"));
    if (pageArg >= 0 && pageArg + 1 < args.size())
        w.showPageByName(args.at(pageArg + 1));
    const int addDirArg = args.indexOf(QStringLiteral("--add-dir"));
    if (addDirArg >= 0 && addDirArg + 1 < args.size())
        w.setAddFolder(args.at(addDirArg + 1));
    // Developer aid: --open-images DIR loads a folder of products as one observation.
    const int openImagesArg = args.indexOf(QStringLiteral("--open-images"));
    if (openImagesArg >= 0 && openImagesArg + 1 < args.size()) {
        const QDir d(args.at(openImagesArg + 1));
        QList<QString> files;
        for (const QString& f : d.entryList({QStringLiteral("*.png")}, QDir::Files, QDir::Name)) files << d.filePath(f);
        QTimer::singleShot(500, &w, [&w, files, d] { QMetaObject::invokeMethod(&w, "onImageReady", Q_ARG(QString, d.dirName()), Q_ARG(QList<QString>, files)); });
    }
    const int addFileArg = args.indexOf(QStringLiteral("--add-file"));
    if (addFileArg >= 0 && addFileArg + 1 < args.size())
        w.showAddFileByName(args.at(addFileArg + 1));
    // Developer aid: --ggak-cadu FILE [TAB] loads saved GGAK frames into the GGAK page.
    const int ggakArg = args.indexOf(QStringLiteral("--ggak-cadu"));
    if (ggakArg >= 0 && ggakArg + 1 < args.size()) {
        const QString tab = ggakArg + 2 < args.size() && !args.at(ggakArg + 2).startsWith(QStringLiteral("--"))
            ? args.at(ggakArg + 2) : QString();
        w.reviewGgakFrames(args.at(ggakArg + 1), tab);
    }
    // Batch export of the Products or Physical data tab, matching their PNG buttons.
    const int ggakPngArg = args.indexOf(QStringLiteral("--ggak-png"));
    if (ggakPngArg >= 0 && ggakPngArg + 2 < args.size()) {
        const QString tab = args.at(ggakPngArg + 1);
        const QString path = args.at(ggakPngArg + 2);
        QTimer::singleShot(500, &w, [&w, tab, path] {
            const bool ok = w.exportGgakPng(tab, path);
            nadirstation::log::write(QStringLiteral("GGAK %1 PNG export %2: %3")
                .arg(tab, ok ? QStringLiteral("ok") : QStringLiteral("failed"), path));
            QCoreApplication::exit(ok ? 0 : 2);
        });
    }
    // Batch export of the same report as the Space Weather tab's PNG button.
    const int weatherPngArg = args.indexOf(QStringLiteral("--space-weather-png"));
    if (weatherPngArg >= 0 && weatherPngArg + 1 < args.size()) {
        const QString path = args.at(weatherPngArg + 1);
        QTimer::singleShot(500, &w, [&w, path] {
            const bool ok = w.exportSpaceWeatherPng(path);
            nadirstation::log::write(QStringLiteral("Space weather PNG export %1: %2")
                .arg(ok ? QStringLiteral("ok") : QStringLiteral("failed"), path));
            QCoreApplication::exit(ok ? 0 : 2);
        });
    }
    const int captureArg = args.indexOf(QStringLiteral("--capture-window"));
    if (captureArg >= 0 && captureArg + 2 < args.size())
        w.scheduleCaptureWindow(args.at(captureArg + 1), args.at(captureArg + 2));
    // Developer aid: --snapshot DIR renders every page to DIR/<n>_<page>.png and exits, so the look
    // can be checked without driving the window by hand.
    const int snapArg = args.indexOf(QStringLiteral("--snapshot"));
    if (snapArg >= 0 && snapArg + 1 < args.size()) {
        const QString dir = args.at(snapArg + 1);
        const int delayArg = args.indexOf(QStringLiteral("--snapshot-delay"));
        const int delayMs = delayArg >= 0 && delayArg + 1 < args.size() ? args.at(delayArg + 1).toInt() : 2500;
        QTimer::singleShot(std::max(500, delayMs), &w, [&w, dir] {
            QDir().mkpath(dir);
            const QStringList pages{QStringLiteral("processing"), QStringLiteral("image"), QStringLiteral("add"),
                                    QStringLiteral("system"), QStringLiteral("telemetry"), QStringLiteral("settings"),
                                    QStringLiteral("ggak"), QStringLiteral("globe"), QStringLiteral("passes")};
            for (int i = 0; i < pages.size(); ++i) {
                w.showPageByName(pages.at(i));
                for (int k = 0; k < 10; ++k) QCoreApplication::processEvents();
                w.grab().save(QDir(dir).filePath(QStringLiteral("%1_%2.png").arg(i).arg(pages.at(i))));
            }
            QCoreApplication::quit();
        });
    }
    const int stressArg = args.indexOf(QStringLiteral("--stress-stop"));
    if (stressArg >= 0 && stressArg + 2 < args.size()) {
        // --stress-stop <wav> <cycles> [sources, e.g. wav,pluto,rtl]
        const QString sources = stressArg + 3 < args.size() && !args.at(stressArg + 3).startsWith(QStringLiteral("--"))
            ? args.at(stressArg + 3) : QStringLiteral("wav");
        w.runStopStress(args.at(stressArg + 1), args.at(stressArg + 2).toInt(), sources);
    }
    const int code = app.exec();
    nadirstation::log::write(QStringLiteral("Application exiting normally (code %1)").arg(code));
    nadirstation::log::flush();
    nadirstation::log::setArmed(0, false);
    nadirstation::log::setArmed(1, false);
    // The watchdog is a std::thread: it must be joined before static destruction, or its own
    // destructor would terminate the process on the way out.
    nadirstation::log::stopWatchdog();
    // Backends live in another module and hold a Vulkan device. Destroying them after Qt has torn
    // itself down is the one order that crashes on Windows, so it is done here, while the application
    // object is still alive.
    nadir::PluginRegistry::instance().releaseBackends();
    return code;
}
