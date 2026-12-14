// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The replay itself: frames in, the same decoders the live path uses, pictures and counts out.
//
// Ported from 2.2.1's CADU page, minus the window. The page drove this from a worker thread with a
// progress bar; here it is a function with a callback, so a tool, a test and (later) a page all run
// one implementation instead of three copies of "read a frame, hand it to the assembler".
#include "cadureplay.h"

#include "elektroxrit.h"
#include "gk2adatalink.h"
#include "gk2adecoder.h"
#include "gk2ahritimages.h"
#include "meteorlrpt.h"
#include "polarhrpt.h"
#include "polarinstruments.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QSaveFile>
#include <QTemporaryDir>

#include <array>
#include <cstring>
#include <memory>
#include <vector>

namespace nadirstation::cadu {

namespace {

constexpr std::array<const char*, 6> kProfileNames{
    "ELEKTRO-L LRIT", "ELEKTRO-L HRIT", "GK-2A LRIT", "GK-2A HRIT", "METEOR-M LRPT", "MetOp AHRPT",
};

constexpr int kFrameBytes = gk2a::kCaduBytes;
constexpr char kMarker[] = "\x1a\xcf\xfc\x1d";

bool writeFile(const QString& path, const QByteArray& data) {
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}

// Which spacecraft a header belongs to. The frame format is CCSDS on every one of these downlinks,
// so the spacecraft id and the virtual channel are what tell them apart -- and a MetOp frame opened
// as GK-2A is the case this exists to refuse.
bool matches(const gk2a::Vcdu& header, Profile profile) {
    if (header.version != 1) return false;
    const bool metop = header.spacecraftId >= 11 && header.spacecraftId <= 13;
    if (profile == Profile::MetopAhrpt) return metop;
    if (metop) return false;
    if (profile == Profile::Gk2aLrit || profile == Profile::Gk2aHrit) return header.spacecraftId == 195;
    if (profile == Profile::MeteorLrpt) return header.vcid == 5 || header.vcid == 63;
    return header.spacecraftId != 195;   // the two ELEKTRO-L profiles share one transfer format
}

// MetOp's path in the page: AVHRR lines plus the other instruments, saved as one observation.
struct MetopProducts {
    polar::AvhrrReader avhrr;
    polar::Imager imager{QStringLiteral("AVHRR"), 2048};
    polar::MetopInstruments instruments;

    void feed(const std::uint8_t* frame) {
        avhrr.feed(frame, imager);
        instruments.feed(frame);
    }

    void save(Result& result) const {
        const QString dir = QDir(result.folder).filePath(QStringLiteral("MetOp"));
        if (!QDir().mkpath(dir)) {
            ++result.writeFailures;
            return;
        }
        const QStringList images = imager.save(dir, QStringLiteral("AVHRR")) + instruments.save(dir);
        result.imageFiles = quint64(images.size());
        QJsonArray products;
        for (const auto& path : images) {
            const auto name = QFileInfo(path).fileName();
            const auto instrument = name.section(QLatin1Char('_'), 0, 0);
            products.append(QJsonObject{{QStringLiteral("path"), name},
                                        {QStringLiteral("type"), QStringLiteral("png")},
                                        {QStringLiteral("instrument"), instrument}});
        }
        QJsonArray extras;
        for (const auto& name : QDir(dir).entryList({QStringLiteral("*.csv")}, QDir::Files))
            extras.append(name);
        const auto first = imager.firstTime().toUTC();
        const int scid = instruments.spacecraftId();
        const QString satellite = scid == 11 ? QStringLiteral("MetOp-B")
                                  : scid == 12 ? QStringLiteral("MetOp-A")
                                  : scid == 13 ? QStringLiteral("MetOp-C")
                                               : QStringLiteral("MetOp");
        const QJsonObject observation{
            {QStringLiteral("schema"), QStringLiteral("NadirStation.Polar.Observation.v1")},
            {QStringLiteral("observation_timestamp"),
             (first.isValid() ? first : QDateTime::currentDateTimeUtc())
                 .toString(QStringLiteral("yyyyMMdd_HHmmss"))},
            {QStringLiteral("first_line_utc"), first.toString(Qt::ISODateWithMs)},
            {QStringLiteral("satellite"), satellite},
            {QStringLiteral("spacecraft_id"), scid},
            {QStringLiteral("service"), QStringLiteral("AHRPT")},
            {QStringLiteral("source"), QStringLiteral("CADU file")},
            {QStringLiteral("imager_lines"), imager.lines()},
            {QStringLiteral("cadus_read"), qint64(result.read)},
            {QStringLiteral("cadus_selected"), qint64(result.accepted)},
            {QStringLiteral("instruments"), instruments.summary()},
            {QStringLiteral("products"), products},
            {QStringLiteral("other_files"), extras}};
        if (!writeFile(QDir(dir).filePath(QStringLiteral("MetOp_Observation.json")),
                       QJsonDocument(observation).toJson()))
            ++result.writeFailures;
    }
};

}  // namespace

QString profileName(Profile profile) { return QString::fromLatin1(kProfileNames[std::size_t(profile)]); }

QList<Profile> allProfiles() {
    return {Profile::ElektroLrit, Profile::ElektroHrit, Profile::Gk2aLrit,
            Profile::Gk2aHrit,    Profile::MeteorLrpt, Profile::MetopAhrpt};
}

std::optional<Profile> detectProfile(const QString& input) {
    QFile stream(input);
    if (!QFileInfo(input).isFile() || !stream.open(QIODevice::ReadOnly)) return std::nullopt;
    const qint64 fileSize = stream.size();
    const qint64 wholeBytes = fileSize - fileSize % kFrameBytes;
    const auto probe = stream.peek(qMin(wholeBytes, qint64(64 * kFrameBytes)));
    for (Profile profile : allProfiles()) {
        std::vector<std::uint8_t> frame;
        frame.resize(std::size_t(kFrameBytes));
        for (qsizetype offset = 0; offset + kFrameBytes <= probe.size(); offset += kFrameBytes) {
            const auto* bytes = probe.constData() + offset;
            if (std::memcmp(bytes, kMarker, 4) != 0) continue;
            std::memcpy(frame.data(), bytes, std::size_t(kFrameBytes));
            if (matches(gk2a::parseVcdu(frame), profile)) return profile;
        }
    }
    return std::nullopt;
}

QString Result::summary() const {
    const QLocale locale;
    const auto n = [&](quint64 value) { return locale.toString(value); };
    QString text = QStringLiteral("%1 frames read · %2 selected · %3 skipped").arg(n(read), n(accepted), n(rejected));
    text += QStringLiteral(" · %1 xRIT files · %2 packet CRC failures").arg(n(files), n(crcFailures));
    text += QStringLiteral(" · %1 images").arg(n(imageFiles));
    if (partialFiles) text += QStringLiteral(" · %1 partial xRIT").arg(n(partialFiles));
    if (tailBytes) text += QStringLiteral(" · %1 trailing bytes skipped").arg(n(tailBytes));
    if (writeFailures) text += QStringLiteral(" · %1 export failures").arg(n(writeFailures));
    if (cancelled) text += QStringLiteral(" · cancelled");
    return text;
}

Result replay(Profile profile, const QString& input, const QString& output, const QString& key,
              bool rawOnly, const std::function<void(int, quint64)>& progress,
              const std::function<bool()>& cancelled) {
    Result result;
    QFile stream(input);
    if (!QFileInfo(input).isFile() || !stream.open(QIODevice::ReadOnly)) {
        result.error = QStringLiteral("Cannot open the input file.");
        return result;
    }

    const qint64 fileSize = stream.size();
    const qint64 wholeBytes = fileSize - fileSize % kFrameBytes;
    result.sourceFrames = quint64(wholeBytes / kFrameBytes);
    result.tailBytes = quint64(fileSize - wholeBytes);

    // Recognise the file before creating anything: a wrong profile is a sentence, not an empty folder.
    const auto probe = stream.peek(qMin(wholeBytes, qint64(64 * kFrameBytes)));
    bool recognized = false;
    std::vector<std::uint8_t> frame;
    frame.resize(std::size_t(kFrameBytes));
    for (qsizetype offset = 0; offset + kFrameBytes <= probe.size(); offset += kFrameBytes) {
        const auto* bytes = probe.constData() + offset;
        if (std::memcmp(bytes, kMarker, 4) != 0) continue;
        std::memcpy(frame.data(), bytes, std::size_t(kFrameBytes));
        if (matches(gk2a::parseVcdu(frame), profile)) {
            recognized = true;
            break;
        }
    }
    if (!recognized) {
        result.error = QStringLiteral("No matching header in the first 64 frames. Select a matching "
                                      "satellite and an aligned 1024-byte, de-randomised CADU file.");
        return result;
    }

    if (!QDir().mkpath(output)) {
        result.error = QStringLiteral("Cannot create the output folder.");
        return result;
    }
    QTemporaryDir session(QDir(output).filePath(
        QStringLiteral("CADU_%1_XXXXXX")
            .arg(QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd_HHmmss")))));
    if (!session.isValid()) {
        result.error = QStringLiteral("Cannot create an output session folder.");
        return result;
    }
    session.setAutoRemove(false);
    result.folder = session.path();

    const bool elektro = profile == Profile::ElektroLrit || profile == Profile::ElektroHrit;

    gk2a::LritFileAssembler assembler;
    assembler.setStrict(true);
    assembler.setLossTolerant(true);
    std::unique_ptr<elektro::XritProducts> elektroImages;
    std::unique_ptr<gk2a::HritImages> gkImages;
    std::unique_ptr<meteor::LrptImages> meteorImages;
    std::unique_ptr<MetopProducts> metop;
    if (elektro && !rawOnly)
        elektroImages = std::make_unique<elektro::XritProducts>(
            profile == Profile::ElektroLrit ? QStringLiteral("LRIT") : QStringLiteral("HRIT"));
    if (profile == Profile::Gk2aHrit && !rawOnly) gkImages = std::make_unique<gk2a::HritImages>();
    if (profile == Profile::MeteorLrpt) meteorImages = std::make_unique<meteor::LrptImages>();
    if (profile == Profile::MetopAhrpt) metop = std::make_unique<MetopProducts>();

    const QString rawDir = QDir(result.folder).filePath(QStringLiteral("xRIT"));
    const auto consume = [&](gk2a::LritFile&& file) {
        ++result.files;
        if (!file.complete || !file.holes.empty()) ++result.partialFiles;
        if (elektroImages) {
            if (result.files % 3 == 0) elektroImages->drain();
            elektroImages->submit(std::move(file), result.folder);
            return;
        }
        auto name = QString::fromStdString(elektro ? elektro::parseXrit(file.bytes).annotation : file.fileName);
        for (auto& ch : name) {
            if (!(ch.isLetterOrNumber() || ch == QLatin1Char('.') || ch == QLatin1Char('-') ||
                  ch == QLatin1Char('_')))
                ch = QLatin1Char('_');
        }
        name = name.left(140);
        while (name.endsWith(QLatin1Char('.'))) name.chop(1);
        if (name.isEmpty()) name = QStringLiteral("file.xrit");
        const QString path = QDir(rawDir).filePath(
            QStringLiteral("%1_%2").arg(result.files, 6, 10, QLatin1Char('0')).arg(name));
        const auto bytes = QByteArray::fromRawData(reinterpret_cast<const char*>(file.bytes.data()),
                                                  qsizetype(file.bytes.size()));
        if (!QDir().mkpath(rawDir) || !writeFile(path, bytes)) ++result.writeFailures;
        if (gkImages) {
            if (result.files % 3 == 0) gkImages->drain();
            if (!gkImages->submit(std::move(file), result.folder, key)) ++result.writeFailures;
        }
    };

    QElapsedTimer elapsed;
    elapsed.start();
    int dataSpacecraft = -1;
    qint64 processed = 0;
    while (processed < wholeBytes && !(cancelled && cancelled())) {
        const auto expected = qMin(qint64(256 * kFrameBytes), wholeBytes - processed);
        const auto chunk = stream.read(expected);
        if (chunk.size() != expected) {
            result.error = QStringLiteral("The input changed or could not be read. Results cover the "
                                          "frames read so far.");
            break;
        }
        for (qsizetype offset = 0; offset < chunk.size() && !(cancelled && cancelled());
             offset += kFrameBytes) {
            const auto* bytes = chunk.constData() + offset;
            ++result.read;
            if (std::memcmp(bytes, kMarker, 4) != 0) {
                ++result.rejected;
                continue;
            }
            std::memcpy(frame.data(), bytes, std::size_t(kFrameBytes));
            const auto header = gk2a::parseVcdu(frame);
            if (!matches(header, profile) ||
                (dataSpacecraft >= 0 && header.spacecraftId != dataSpacecraft)) {
                ++result.rejected;
                continue;
            }
            ++result.accepted;
            if (header.vcid != 63 && dataSpacecraft < 0) dataSpacecraft = header.spacecraftId;
            auto& channel = result.channels[std::make_pair(int(header.spacecraftId), int(header.vcid))];
            if (channel.frames && header.vcid != 63) {
                const auto step = (header.counter - channel.last) & 0xffffffu;
                if (step > 1 && step < 0x800000u) channel.missing += step - 1;
                else if (step != 1) ++channel.otherJumps;
            }
            channel.last = header.counter;
            ++channel.frames;
            if (meteorImages) meteorImages->feed(frame);
            else if (metop) metop->feed(frame.data());
            else
                for (auto& file : assembler.feed(frame)) consume(std::move(file));
        }
        processed += chunk.size();
        if (progress && elapsed.elapsed() >= 125) {
            progress(int(1000.0 * double(processed) / double(wholeBytes)), result.read);
            elapsed.restart();
        }
    }
    result.cancelled = cancelled && cancelled();
    if (progress) progress(-1, result.read);
    for (auto& file : assembler.flush()) consume(std::move(file));
    result.crcFailures = assembler.crcFailures;

    if (elektroImages) {
        elektroImages->finalize();
        for (const auto& observation : elektroImages->take().completed)
            result.imageFiles += quint64(observation.second.size());
        result.writeFailures += elektroImages->skippedImages() + elektroImages->archiveFailures();
    }
    if (gkImages) {
        gkImages->drain();
        gkImages->requestFinalize();
        gkImages->drain();
        for (const auto& observation : gkImages->takeCompleted())
            result.imageFiles += quint64(observation.paths.size());
    }
    if (meteorImages && meteorImages->segments()) {
        result.imageFiles = quint64(meteorImages->save(result.folder).size() +
                                    meteorImages->saveDerived(result.folder).size());
    }
    if (metop && dataSpacecraft >= 0) metop->save(result);

    QByteArray csv("SCID,VCID,Frames,Estimated missing,Other counter jumps\n");
    for (const auto& [ids, counts] : result.channels) {
        csv += QStringLiteral("%1,%2,%3,%4,%5\n")
                   .arg(ids.first)
                   .arg(ids.second)
                   .arg(counts.frames)
                   .arg(counts.missing)
                   .arg(counts.otherJumps)
                   .toUtf8();
    }
    if (!writeFile(QDir(result.folder).filePath(QStringLiteral("cadu_channels.csv")), csv))
        ++result.writeFailures;
    return result;
}

}  // namespace nadirstation::cadu
