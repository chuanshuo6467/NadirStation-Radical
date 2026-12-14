// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#include <nadir/core/PluginRegistry.h>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QPluginLoader>

#include <cstdio>
#include <QJsonObject>

namespace nadir {
namespace {

// Both paths come from QFileInfo::canonicalFilePath(), which resolves symlinks and normalises the
// case as the filesystem spells it, so this comparison is not fooled by an alias.
bool insideRoot(const QString& canonicalFile, const QStringList& roots) {
    for (const auto& root : roots) {
        if (root.isEmpty()) continue;
        if (canonicalFile == root) return true;
        if (canonicalFile.startsWith(root + QLatin1Char('/'))) return true;
    }
    return false;
}

QString hashOf(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&file)) return {};
    return QString::fromLatin1(hash.result().toHex());
}

// The sidecar sits beside the library and is named after it: sdr_pluto.dll -> sdr_pluto.json.
QString sidecarPath(const QString& canonical) {
    const QFileInfo info(canonical);
    return info.absolutePath() + QLatin1Char('/') + info.completeBaseName() + QStringLiteral(".json");
}

}  // namespace

PluginRegistry& PluginRegistry::instance() {
    static PluginRegistry registry;
    return registry;
}

void PluginRegistry::setSearchPaths(const QStringList& paths) {
    searchPaths_ = paths;
    roots_.clear();
}

void PluginRegistry::ensureRoots() {
    if (!roots_.isEmpty() || searchPaths_.isEmpty()) return;
    // Tear the backends down while Qt is still standing. The registry is a static, so its destructor
    // runs after QCoreApplication's -- too late for an object that lives in a plugin. A post routine
    // runs at the right moment, and every test and tool that scans the plugin directory gets it
    // without having to remember.
    if (!postRoutineRegistered_) {
        qAddPostRoutine([] { PluginRegistry::instance().releaseBackends(); });
        postRoutineRegistered_ = true;
    }

    for (const auto& path : searchPaths_) {
        const auto canonical = QDir(path).canonicalPath();
        if (!canonical.isEmpty()) roots_.append(canonical);
    }
}

bool PluginRegistry::trustedPath(const QString& path, QString* why) {
    ensureRoots();
    if (path.isEmpty()) {
        if (why) *why = QStringLiteral("no file name");
        return false;
    }
    if (!insideRoot(path, roots_)) {
        if (why)
            *why = QStringLiteral("%1: outside the plugin directory (%2)")
                       .arg(QFileInfo(path).fileName(), roots_.value(0, QStringLiteral("none configured")));
        return false;
    }
    return true;
}

void PluginRegistry::scan() {
    if (searchPaths_.isEmpty()) {
        const QString appDir = QCoreApplication::applicationDirPath();
        searchPaths_.append(QDir(appDir).filePath(QStringLiteral("plugins")));
#ifdef Q_OS_ANDROID
        // An Android package has no writable folder beside the executable: libraries bundled with
        // the APK are unpacked into the native library directory, which is what applicationDirPath()
        // points at. Plugins shipped there ("libsdr_rtlsdr.so", "libpipe_gk2a_hrit.so") are found by
        // the same *.so filter.
        if (!searchPaths_.contains(appDir)) searchPaths_.append(appDir);
#endif
    }
    ensureRoots();
    const QStringList filters =
#ifdef Q_OS_WIN
        {QStringLiteral("*.dll")};
#elif defined(Q_OS_MACOS)
        {QStringLiteral("*.dylib")};
#else
        {QStringLiteral("*.so")};
#endif

    for (const auto& path : searchPaths_) {
        QDir dir(path);
        if (!dir.exists()) continue;
        for (const auto& entry : dir.entryInfoList(filters, QDir::Files, QDir::Name)) {
            // Canonical, not absolute: a symlink into a home directory is not a plugin in the
            // plugin directory, whatever it points at.
            const auto file = entry.canonicalFilePath();
            if (file.isEmpty() || scanned_.contains(file)) continue;
            loadFile(file);   // records the file in scanned_, so a second scan is a no-op
        }
    }
}

bool PluginRegistry::loadFile(const QString& path, QString* error) {
    const auto canonical = QFileInfo(path).canonicalFilePath();
    QString why;
    if (canonical.isEmpty()) {
        const auto message = QStringLiteral("%1: no such file").arg(QFileInfo(path).fileName());
        errors_.append(message);
        if (error) *error = message;
        return false;
    }
    if (!trustedPath(canonical, &why)) {
        errors_.append(why);
        if (error) *error = why;
        return false;
    }
    if (scanned_.contains(canonical)) return true;   // scan() recorded it before calling in
    scanned_.append(canonical);

    // Read what the plugin says about itself before trusting it with a single instruction. The hash
    // is always computed, because it is what a published index can be compared against; the sidecar
    // is optional, and when it exists its ABI and Qt have to match this build.
    pending_ = PluginRecord{};
    pending_.fileName = QFileInfo(canonical).fileName();
    pending_.path = canonical;
    pending_.sha256 = hashOf(canonical);

    const QString sidecar = sidecarPath(canonical);
    if (QFileInfo::exists(sidecar)) {
        QFile file(sidecar);
        if (file.open(QIODevice::ReadOnly)) {
            const auto object = QJsonDocument::fromJson(file.readAll()).object();
            if (object.contains(QStringLiteral("abi"))) pending_.abi = object.value(QStringLiteral("abi")).toInt(-1);
            if (pending_.abi >= 0 && pending_.abi != sdk::kAbiVersion) {
                const auto message =
                    QStringLiteral("%1: built for SDK %2, this build speaks %3 -- rebuild it against this SDK")
                        .arg(pending_.fileName).arg(pending_.abi).arg(sdk::kAbiVersion);
                errors_.append(message);
                if (error) *error = message;
                return false;
            }
            const auto qt = object.value(QStringLiteral("qt")).toString();
            const auto ours = QString::fromLatin1(QT_VERSION_STR);
            if (!qt.isEmpty() && qt != ours && qt.section(QLatin1Char('.'), 0, 1) != ours.section(QLatin1Char('.'), 0, 1)) {
                const auto message = QStringLiteral("%1: built against Qt %2, this build is Qt %3")
                                         .arg(pending_.fileName, qt, ours);
                errors_.append(message);
                if (error) *error = message;
                return false;
            }
            pending_.capabilities = object.value(QStringLiteral("capabilities")).toVariant().toStringList();
            pending_.verified = pending_.abi >= 0;
        }
    }

    auto* loader = new QPluginLoader(canonical);
    // Keep the plugin loaded even when no object of it is alive: a pipeline is created and destroyed
    // per reception, and reloading the library between passes costs seconds on a spinning disk.
    loader->setLoadHints(QLibrary::PreventUnloadHint);

    const auto instance = loader->instance();
    if (!instance) {
        const auto message = QStringLiteral("%1: %2").arg(pending_.fileName, loader->errorString());
        errors_.append(message);
        if (error) *error = message;
        delete loader;
        return false;
    }

    if (adopt(loader, canonical)) {
        loaders_.append(loader);
        records_.append(pending_);
        pending_ = PluginRecord{};
        return true;
    }

    const auto message = QStringLiteral("%1: not a Nadir Station plugin").arg(pending_.fileName);
    errors_.append(message);
    if (error) *error = message;
    loader->unload();
    delete loader;
    pending_ = PluginRecord{};
    return false;
}

PluginRegistry::~PluginRegistry() {
    // Only while Qt is still alive. The object lives in another module and holds a Vulkan device;
    // tearing it down after the application object has gone is the one order that crashes, and a
    // process that is already exiting does not need the device freed for it.
    if (QCoreApplication::instance()) releaseBackends();
}

void PluginRegistry::releaseBackends() {
    // A backend is created at load and lives as long as the registry, so it has to be destroyed
    // before the module that allocated it goes away -- and through that module, not through this
    // one, because they do not share a heap.
    for (auto it = backendInstances_.begin(); it != backendInstances_.end(); ++it) {
        if (auto* plugin = backendHooks_.value(it.key()))
            plugin->destroyBackend(it.value());
    }
    backendInstances_.clear();
    backendHooks_.clear();
}

QList<PluginRegistry::BackendRecord> PluginRegistry::backends() const {
    QList<BackendRecord> list;
    for (auto it = backendInstances_.begin(); it != backendInstances_.end(); ++it) {
        BackendRecord record;
        record.name = it.key();
        record.available = it.value() && it.value()->available();
        record.report = it.value() ? it.value()->report() : QStringLiteral("not created");
        list.append(record);
    }
    std::sort(list.begin(), list.end(), [](const BackendRecord& a, const BackendRecord& b) {
        return a.name < b.name;
    });
    return list;
}

void PluginRegistry::addBackendHooks(sdk::IBackendPlugin* plugin) {
    // Created here rather than on first use: whether the device exists is a property of the machine
    // and a property of the install, and a chain that asks for a backend should be told no before it
    // starts rather than half way through a block.
    sdk::IDspBackend* backend = plugin->createBackend();
    if (!backend) {
        errors_.append(QStringLiteral("a backend plugin did not create a backend"));
        return;
    }
    const auto name = backend->name();
    backendHooks_.insert(name, plugin);
    backendInstances_.insert(name, backend);
    pending_.provides.append(QStringLiteral("backend %1").arg(name));
}

bool PluginRegistry::adopt(QPluginLoader* loader, const QString& path) {
    QObject* instance = loader->instance();
    bool adopted = false;

    const auto checkAbi = [path, this](int abi, const char* kind) {
        if (abi == sdk::kAbiVersion) return true;
        errors_.append(QStringLiteral("%1: %2 built for SDK %3, this build speaks %4")
                           .arg(QFileInfo(path).fileName(), QString::fromLatin1(kind))
                           .arg(abi).arg(sdk::kAbiVersion));
        return false;
    };

    if (auto* pipelines = qobject_cast<sdk::IPipelinePlugin*>(instance)) {
        if (!checkAbi(pipelines->abiVersion(), "pipeline")) return false;
        addPipelineHooks(pipelines, loader);
        adopted = true;
    }
    if (auto* receivers = qobject_cast<sdk::IReceiverPlugin*>(instance)) {
        if (!checkAbi(receivers->abiVersion(), "receiver")) return false;
        addReceiverHooks(receivers, loader);
        adopted = true;
    }
    if (auto* stages = qobject_cast<sdk::IStagePlugin*>(instance)) {
        if (!checkAbi(stages->abiVersion(), "stage")) return false;
        addStageHooks(stages, loader);
        adopted = true;
    }
    if (auto* backends = qobject_cast<sdk::IBackendPlugin*>(instance)) {
        if (!checkAbi(backends->abiVersion(), "backend")) return false;
        addBackendHooks(backends);
        adopted = true;
    }
    return adopted;
}

void PluginRegistry::addPipelineHooks(sdk::IPipelinePlugin* plugin, QPluginLoader*) {
    for (const auto& info : plugin->pipelines()) {
        if (pipelineHooks_.contains(info.id)) {
            errors_.append(QStringLiteral("pipeline %1: already provided, %2 ignored").arg(info.id, info.name));
            continue;
        }
        pipelineHooks_.insert(info.id, PipelineHook{plugin, info.id});
        pipelineInfo_.append(info);
        pending_.provides.append(QStringLiteral("pipeline %1").arg(info.id));
    }
}

void PluginRegistry::addReceiverHooks(sdk::IReceiverPlugin* plugin, QPluginLoader*) {
    for (const auto& info : plugin->receivers()) {
        if (receiverHooks_.contains(info.id)) {
            errors_.append(QStringLiteral("receiver %1: already provided, %2 ignored").arg(info.id, info.name));
            continue;
        }
        receiverHooks_.insert(info.id, ReceiverHook{plugin, info.id});
        receiverInfo_.append(info);
        receiverFields_.insert(info.id, plugin->fields(info.id));
        pending_.provides.append(QStringLiteral("receiver %1").arg(info.id));
    }
}

void PluginRegistry::addStageHooks(sdk::IStagePlugin* plugin, QPluginLoader*) {
    for (const auto& info : plugin->stages()) {
        // Last one wins on purpose: a separate stage plugin is how a replacement for a stage the
        // DSP library already provides gets loaded.
        stageHooks_.insert(info.id, StageHook{plugin, info.id});
        stageDetails_.insert(info.id, info);
        bool replaced = false;
        for (auto& existing : stageInfo_) {
            if (existing.id == info.id) { existing = info; replaced = true; break; }
        }
        if (!replaced) stageInfo_.append(info);
        pending_.provides.append(QStringLiteral("stage %1").arg(info.id));
    }
}

PluginRegistry::PipelineHandle PluginRegistry::createPipeline(const QString& id) const {
    const auto hook = pipelineHooks_.constFind(id);
    if (hook == pipelineHooks_.constEnd()) return {};
    auto* pipeline = hook->plugin->createPipeline(hook->id);
    if (!pipeline) return {};
    return PipelineHandle(hook->plugin, pipeline);
}

sdk::ReceiverInfo PluginRegistry::receiverInfo(const QString& id) const {
    for (const auto& info : receiverInfo_)
        if (info.id == id) return info;
    return {};
}

PluginRegistry::ReceiverHandle PluginRegistry::createReceiver(const QString& id) const {
    const auto hook = receiverHooks_.constFind(id);
    if (hook == receiverHooks_.constEnd()) return {};
    auto* receiver = hook->plugin->createReceiver(hook->id);
    if (!receiver) return {};
    return ReceiverHandle(hook->plugin, receiver);
}

PluginRegistry::StageHandle PluginRegistry::createStage(const QString& id) const {
    const auto hook = stageHooks_.constFind(id);
    if (hook == stageHooks_.constEnd()) return {};
    auto* stage = hook->plugin->createStage(hook->id);
    if (!stage) return {};
    return StageHandle(hook->plugin, stage);
}

}  // namespace nadir
