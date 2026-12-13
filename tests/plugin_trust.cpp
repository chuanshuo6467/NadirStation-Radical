// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// Plugin trust test.
//
// A plugin is a program the user installed, so the only thing worth asserting is what may be loaded
// and what may not: every library comes from the plugin directory by canonical path, comes with a
// SHA-256, and comes with a sidecar whose ABI and Qt numbers agree with this build. The assertion that
// matters most is the negative one -- the same bytes copied outside that directory are refused, with a
// reason that says so.

#include <nadir/core/PluginRegistry.h>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <cstdio>

namespace {

int failures = 0;

void check(bool condition, const QString& what) {
    if (condition) return;   // silence is the pass, as in plugin_smoke
    std::printf("FAILED: %s\n", qPrintable(what));
    ++failures;
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);

    auto& registry = nadir::PluginRegistry::instance();
    registry.scan();

    const QDir pluginDir(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("plugins")));
    const auto root = pluginDir.canonicalPath();
    const auto loaded = registry.loadedPlugins();
    check(!loaded.isEmpty(), QStringLiteral("at least one plugin loaded from %1").arg(root));

    for (const auto& plugin : loaded) {
        check(plugin.path.startsWith(root + QLatin1Char('/')),
              QStringLiteral("%1 came from inside the plugin directory").arg(plugin.fileName));
        check(plugin.sha256.size() == 64,
              QStringLiteral("%1 has a SHA-256").arg(plugin.fileName));
        check(plugin.abi == nadir::sdk::kAbiVersion,
              QStringLiteral("%1 declares SDK %2").arg(plugin.fileName).arg(nadir::sdk::kAbiVersion));
        check(plugin.verified,
              QStringLiteral("%1 has a sidecar this build agrees with").arg(plugin.fileName));
        check(!plugin.provides.isEmpty(),
              QStringLiteral("%1 says what it provides").arg(plugin.fileName));
    }

    // The same library, somewhere else. Nothing about the file changed, which is exactly why the
    // answer has to come from its location rather than from what it contains.
    if (!loaded.isEmpty()) {
        QTemporaryDir outside;
        const QFileInfo source(loaded.first().path);
        const auto copy = outside.filePath(source.fileName());
        check(QFile::copy(source.absoluteFilePath(), copy), QStringLiteral("the copy was made at all"));

        QString why;
        const bool accepted = registry.loadFile(copy, &why);
        check(!accepted, QStringLiteral("a copy outside the plugin directory is refused"));
        check(why.contains(QStringLiteral("outside")),
              QStringLiteral("and the reason names the directory: %1").arg(why));
    }

    // A file that is not there at all, to keep the two refusals apart.
    {
        QString why;
        check(!registry.loadFile(QStringLiteral("no-such-plugin.dll"), &why),
              QStringLiteral("a missing file is refused"));
        check(why.contains(QStringLiteral("no such file")),
              QStringLiteral("and says it is missing: %1").arg(why));
    }

    if (failures == 0) {
        std::printf("%d plugin(s): all inside %s, hashes and sidecars checked, a copy outside refused\n",
                    static_cast<int>(loaded.size()), qPrintable(root));
        return 0;
    }
    std::printf("%d check(s) failed\n", failures);
    return 1;
}
