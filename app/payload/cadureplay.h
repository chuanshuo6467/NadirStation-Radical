// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// Replaying a saved CADU file through the same decoders the live receiver uses.
//
// A recording of a downlink is often kept as transfer frames rather than IQ: 1024-byte CADUs with
// the 0x1ACFFC1D marker, already de-randomised. What is missing to see the pictures is everything
// after the frame -- the file assembler, the xRIT interpretation, the imager, the instruments --
// and that is exactly what the live path already does. So this is not a second decoder: it is the
// same classes, fed from a file instead of from a demodulator, with a count of what was skipped
// and why.
//
// The six profiles are the downlinks whose frame formats this application carries. The header
// decides: a file is accepted only if the first frames parse as the selected spacecraft, so a
// MetOp file opened as "GK-2A LRIT" says so instead of writing plausible nonsense.

#include <QList>
#include <optional>
#include <QString>

#include <cstdint>
#include <functional>
#include <map>
#include <utility>

namespace nadirstation::cadu {

enum class Profile {
    ElektroLrit = 0,
    ElektroHrit,
    Gk2aLrit,
    Gk2aHrit,
    MeteorLrpt,
    MetopAhrpt,
};

QString profileName(Profile profile);
QList<Profile> allProfiles();

// The profile whose header the first frames carry, or nothing when none does. A tool uses it to run
// without being told; the page uses it to preselect the list.
std::optional<Profile> detectProfile(const QString& input);

// One virtual channel of the file: how many frames carried it, and what the 24-bit counter says
// about the ones that are not there. A replay's job includes telling the operator that half the
// frames were missing before a picture looks odd.
struct ChannelStat {
    quint64 frames = 0;
    quint64 missing = 0;
    quint64 otherJumps = 0;
    quint32 last = 0;
};

struct Result {
    QString folder;      // the session folder that was created; empty when nothing was read
    QString error;       // a sentence for the operator; empty on success
    quint64 sourceFrames = 0;   // whole frames the file could hold
    quint64 read = 0;
    quint64 accepted = 0;
    quint64 rejected = 0;
    quint64 tailBytes = 0;      // bytes after the last whole frame
    quint64 files = 0;          // assembled xRIT files
    quint64 partialFiles = 0;   // files with holes in them
    quint64 imageFiles = 0;
    quint64 crcFailures = 0;
    quint64 writeFailures = 0;
    bool cancelled = false;
    std::map<std::pair<int, int>, ChannelStat> channels;   // (spacecraft, vcid)

    QString summary() const;
};

// Reads `input`, writes into a new session folder under `output`. `key` is the decryption key file's
// contents, for the downlinks that need one; `rawOnly` keeps the assembled xRIT files without
// interpreting them into pictures.
// `progress` is called with a percentage (or -1 when finished) and frames read; `cancelled` is
// polled between chunks and ends the replay with `Result::cancelled` set.
Result replay(Profile profile, const QString& input, const QString& output, const QString& key = QString(),
              bool rawOnly = false, const std::function<void(int, quint64)>& progress = {},
              const std::function<bool()>& cancelled = {});

}  // namespace nadirstation::cadu
