// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// Flow: the nodes that exist for the shape of the graph rather than for what they do to a sample.
//
// A fan-out needs no node at all -- one output, several wires, every reader sees the same buffer. A
// fan-*in* does: two streams arriving at one node have to be given an order, and that order has to be
// written down somewhere the document can state it. That is `blocks.sync` and nothing else, which is
// why it is a stage and why its declaration has to exist before the runner will join anything.

#include "StageCommon.h"
#include "StageRegistry.h"

#include <QString>

namespace {

using nadir::dspstages::Buffer;
using nadir::dspstages::IDspStage;

// ---------------------------------------------------------------------------------------------
// The explicit join. Two or more wires feed it, the runner concatenates them in port order, and this
// stage hands the result on unchanged. It does not align them, group them or drop anything: a node
// that silently reordered samples would make "which sample is this" unanswerable, and that question
// is what the whole block-index contract exists to keep answerable.
//
// Constant-offset alignment between two streams of the same rate is the one thing it does offer, and
// it says so in its parameters rather than guessing: `offset` in elements, applied to the second and
// later inputs.
class SyncNode final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("blocks.sync"); }

    bool configure(const QJsonObject& p) override {
        offset_ = p.value(QStringLiteral("offset")).toInt(0);
        reset();
        return true;
    }

    void reset() override {
        seen_ = 0;
        carried_ = 0;
    }

    bool process(const Buffer& in, Buffer& out) override {
        // The kind is whatever arrived; the runner has already checked that every input agrees.
        out.kind = in.kind;
        if (offset_ > 0 && seen_ == 0) {
            // Drop the first `offset` elements of the first joined block, so the two streams line up
            // the way the document says they do.
            const auto skip = std::size_t(offset_);
            if (in.iq.size() > skip) out.iq.assign(in.iq.begin() + skip, in.iq.end());
            else if (in.soft.size() > skip) out.soft.assign(in.soft.begin() + skip, in.soft.end());
            else if (in.bytes.size() > skip) out.bytes.assign(in.bytes.begin() + skip, in.bytes.end());
            carried_ = skip;
        } else {
            out.iq = in.iq;
            out.soft = in.soft;
            out.bytes = in.bytes;
        }
        ++seen_;
        return true;
    }

    QJsonObject metrics() const override {
        QJsonObject o;
        o.insert(QStringLiteral("joins"), static_cast<qint64>(seen_));
        if (carried_) o.insert(QStringLiteral("droppedOnFirstJoin"), static_cast<qint64>(carried_));
        return o;
    }

private:
    int offset_ = 0;
    quint64 seen_ = 0;
    quint64 carried_ = 0;
};

}  // namespace

namespace nadir::dspstages {

void addFlow(std::vector<Entry>& entries) {
    entries.push_back(Entry{
        StageInfo{QStringLiteral("blocks.sync"), QStringLiteral("Join"),
                  QStringLiteral("Joins two or more wires into one stream, in port order. The only node "
                                 "a graph may give more than one input."),
                  Buffer::Kind::None,   // takes whatever arrives
                  Buffer::Kind::None,   // and produces it unchanged
                  false, nadir::sdk::StageRole::Processing,
                  0, 1},                // any number of inputs, one output
        [] { return static_cast<IDspStage*>(new SyncNode); }});
}

}  // namespace nadir::dspstages
