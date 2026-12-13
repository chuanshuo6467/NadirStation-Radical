// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#include "pluginregistry.h"

#include "runtime_logger.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLibrary>
#include <QPluginLoader>

#include <algorithm>

namespace nadirstation {

PluginRegistry& PluginRegistry::instance() {
    static PluginRegistry registry;
    return registry;
}

void PluginRegistry::scan(const QStringList& directories) {
    QStringList paths = directories;
    if (paths.isEmpty())
        paths.append(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("plugins")));

    const QStringList filters =
#ifdef Q_OS_WIN
        {QStringLiteral("*.dll")};
#elif defined(Q_OS_MACOS)
        {QStringLiteral("*.dylib")};
#else
        {QStringLiteral("*.so")};
#endif

    for (const auto& path : paths) {
        QDir dir(path);
        if (!dir.exists()) continue;
        for (const auto& entry : dir.entryInfoList(filters, QDir::Files, QDir::Name)) {
            const auto file = entry.absoluteFilePath();
            if (scanned_.contains(file)) continue;
            scanned_.append(file);
            loadFile(file);
        }
    }

    std::stable_sort(receiverInfo_.begin(), receiverInfo_.end(),
                     [](const sdk::ReceiverInfo& a, const sdk::ReceiverInfo& b) {
                         if (a.order != b.order) return a.order < b.order;
                         return a.id < b.id;
                     });
}

bool PluginRegistry::scanOnce() {
    if (scannedOnce_) return false;
    scannedOnce_ = true;
    scan();
    return true;
}

void PluginRegistry::loadFile(const QString& path) {
    auto* loader = new QPluginLoader(path);
    // Keep the library loaded even when no object of it is alive: a receiver is created per start
    // and destroyed on stop, and reloading the DLL between passes costs a disk seek and the
    // driver's own library re-resolution on Windows.
    loader->setLoadHints(QLibrary::PreventUnloadHint);

    QObject* instance = loader->instance();
    if (instance == nullptr) {
        errors_.append(QStringLiteral("%1: %2").arg(QFileInfo(path).fileName(), loader->errorString()));
        delete loader;
        return;
    }

    auto* plugin = qobject_cast<sdk::IReceiverPlugin*>(instance);
    if (plugin == nullptr) {
        errors_.append(QStringLiteral("%1: not an input plugin").arg(QFileInfo(path).fileName()));
        loader->unload();
        delete loader;
        return;
    }

    if (plugin->abiVersion() != sdk::kAbiVersion) {
        errors_.append(QStringLiteral("%1: built for plugin interface %2, this build speaks %3")
                           .arg(QFileInfo(path).fileName())
                           .arg(plugin->abiVersion())
                           .arg(sdk::kAbiVersion));
        loader->unload();
        delete loader;
        return;
    }

    // A plugin cannot reach the host's log file across the module boundary; this is the one door.
    plugin->setLogSink([](const QString& message) { nadirstation::log::write(message); });

    adopt(plugin, path);
    loaders_.append(loader);
}

void PluginRegistry::adopt(sdk::IReceiverPlugin* plugin, const QString& path) {
    int added = 0;
    for (const auto& info : plugin->receivers()) {
        if (hooks_.contains(info.id)) {
            errors_.append(QStringLiteral("receiver %1: already provided, %2 ignored")
                               .arg(info.id, info.name));
            continue;
        }
        hooks_.insert(info.id, ReceiverHook{plugin, info.id});
        receiverInfo_.append(info);
        fields_.insert(info.id, plugin->fields(info.id));
        ++added;
    }
    if (added == 0 && plugin->receivers().isEmpty())
        errors_.append(QStringLiteral("%1: declares no receivers").arg(QFileInfo(path).fileName()));
}

QList<sdk::DeviceField> PluginRegistry::receiverFields(const QString& id) const {
    return fields_.value(id);
}

sdk::ReceiverInfo PluginRegistry::receiverInfo(const QString& id) const {
    for (const auto& info : receiverInfo_)
        if (info.id == id) return info;
    return {};
}

bool PluginRegistry::contains(const QString& id) const {
    return hooks_.contains(id);
}

PluginRegistry::ReceiverHandle PluginRegistry::create(const QString& id) const {
    const auto hook = hooks_.constFind(id);
    if (hook == hooks_.constEnd()) return {};
    sdk::IReceiver* receiver = hook->plugin->createReceiver(hook->id);
    if (receiver == nullptr) return {};
    return ReceiverHandle{receiver, hook->plugin};
}

void PluginRegistry::destroy(ReceiverHandle& handle) const {
    if (handle.plugin != nullptr) handle.plugin->destroyReceiver(handle.receiver);
    handle = {};
}

}  // namespace nadirstation
