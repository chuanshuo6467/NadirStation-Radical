// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// A saved CADU file through the application's own decoders, from the command line.
//
// The same replay the page runs: assemble the xRIT files, interpret them into pictures, count what
// was skipped. Useful for checking a recording without opening the window, and for the case that
// matters when a picture looks wrong -- "was it the file or the decoder?" answered by running the
// builder's own binary over it.
//
//   NadirStation_CaduReplay <file.cadu> [--profile NAME] [--out DIR] [--key FILE] [--raw] [--list]
//
// With no --profile the file is probed and the matching one is used; --list prints the six names.

#include "cadureplay.h"

#include <QCoreApplication>
#include <QFile>
#include <QStringList>
#include <QTextStream>

#include <cstdio>

namespace {

void usage() {
    std::printf("usage: NadirStation_CaduReplay <file.cadu> [--profile NAME] [--out DIR] [--key FILE]"
                " [--raw] [--list]\n");
    std::printf("profiles:\n");
    for (auto profile : nadirstation::cadu::allProfiles())
        std::printf("  %s\n", qUtf8Printable(nadirstation::cadu::profileName(profile)));
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    const auto args = app.arguments();
    QString input, output = QStringLiteral("."), keyPath, profileName;
    bool rawOnly = false;
    for (int i = 1; i < args.size(); ++i) {
        const QString arg = args.at(i);
        if (arg == QLatin1String("--list")) {
            usage();
            return 0;
        }
        if (arg == QLatin1String("--raw")) rawOnly = true;
        else if (arg == QLatin1String("--profile") && i + 1 < args.size()) profileName = args.at(++i);
        else if (arg == QLatin1String("--out") && i + 1 < args.size()) output = args.at(++i);
        else if (arg == QLatin1String("--key") && i + 1 < args.size()) keyPath = args.at(++i);
        else if (!arg.startsWith(QLatin1String("--"))) input = arg;
    }
    if (input.isEmpty()) {
        usage();
        return 2;
    }

    QString key;
    if (!keyPath.isEmpty()) {
        QFile file(keyPath);
        if (!file.open(QIODevice::ReadOnly)) {
            std::printf("cannot read the key file: %s\n", qUtf8Printable(keyPath));
            return 2;
        }
        key = QString::fromLatin1(file.readAll());
    }

    nadirstation::cadu::Profile profile = nadirstation::cadu::Profile::Gk2aLrit;
    if (profileName.isEmpty()) {
        const auto detected = nadirstation::cadu::detectProfile(input);
        if (!detected) {
            std::printf("no profile matches the first 64 frames of %s\n", qUtf8Printable(input));
            return 1;
        }
        profile = *detected;
        std::printf("profile: %s (detected)\n", qUtf8Printable(nadirstation::cadu::profileName(profile)));
    } else {
        bool found = false;
        for (auto candidate : nadirstation::cadu::allProfiles()) {
            if (nadirstation::cadu::profileName(candidate).compare(profileName, Qt::CaseInsensitive) == 0 ||
                nadirstation::cadu::profileName(candidate).startsWith(profileName, Qt::CaseInsensitive)) {
                profile = candidate;
                found = true;
                break;
            }
        }
        if (!found) {
            std::printf("unknown profile: %s\n", qUtf8Printable(profileName));
            usage();
            return 2;
        }
    }

    int lastPercent = -2;
    const auto result = nadirstation::cadu::replay(
        profile, input, output, key, rawOnly,
        [&lastPercent](int percent, quint64 frames) {
            if (percent < 0) {
                std::printf("\rframes read: %llu\n", static_cast<unsigned long long>(frames));
                return;
            }
            if (percent == lastPercent) return;
            lastPercent = percent;
            std::printf("\r%3d%%  frames read: %llu", percent, static_cast<unsigned long long>(frames));
        });

    if (!result.error.isEmpty()) std::printf("%s\n", qUtf8Printable(result.error));
    if (result.folder.isEmpty()) return 1;
    std::printf("%s\n", qUtf8Printable(result.summary()));
    std::printf("folder: %s\n", qUtf8Printable(result.folder));
    return result.writeFailures == 0 && result.error.isEmpty() ? 0 : 1;
}
