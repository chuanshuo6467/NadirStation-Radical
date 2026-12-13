// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// What the build can load, found at run time.
//
// One place that knows about QPluginLoader, the ABI number and the plugin directory. Everything
// above it asks for a receiver by id and gets either one or a reason; nothing above it names a
// device. A plugin that fails to load is recorded rather than fatal, so a build with a missing
// driver still starts and the About box can say which one is missing.

#include <nadir/sdk/IReceiver.h>

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>

namespace nadirstation {

namespace sdk = nadir::sdk;

class PluginRegistry {
public:
    // The receiver and the plugin that created it, which is the only thing that may destroy it.
    struct ReceiverHandle {
        sdk::IReceiver* receiver = nullptr;
        sdk::IReceiverPlugin* plugin = nullptr;
        explicit operator bool() const { return receiver != nullptr; }
    };

    static PluginRegistry& instance();

    // Loads every plugin in the given directories, or in <application dir>/plugins when none is
    // given. Safe to call twice: a file already scanned is skipped.
    void scan(const QStringList& directories = {});
    bool scanOnce();                       // the first call does the work, later calls return false

    // In list order: the `order` each plugin asked for, ties broken by id so the list is stable.
    const QList<sdk::ReceiverInfo>& receivers() const { return receiverInfo_; }
    QList<sdk::DeviceField> receiverFields(const QString& id) const;
    sdk::ReceiverInfo receiverInfo(const QString& id) const;
    bool contains(const QString& id) const;

    ReceiverHandle create(const QString& id) const;
    void destroy(ReceiverHandle& handle) const;

    QStringList errors() const { return errors_; }
    int loadedPlugins() const { return loaders_.size(); }

private:
    struct ReceiverHook {
        sdk::IReceiverPlugin* plugin = nullptr;
        QString id;
    };

    void loadFile(const QString& path);
    void adopt(sdk::IReceiverPlugin* plugin, const QString& path);

    QStringList scanned_;
    QStringList errors_;
    QList<void*> loaders_;                 // QPluginLoader*, kept alive for the run
    QHash<QString, ReceiverHook> hooks_;
    QList<sdk::ReceiverInfo> receiverInfo_;
    QHash<QString, QList<sdk::DeviceField>> fields_;
    bool scannedOnce_ = false;
};

}  // namespace nadirstation
