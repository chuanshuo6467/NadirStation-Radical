// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// The rows the selected input wants, in the panel that used to be written by hand.
//
// It is a QObject and not a widget: the panel is a corner of a grid the page already owns, and the
// rows have to sit where the hand-written ones sat -- after "Input" and "DC blocking", in the same
// two columns. So this inserts widgets into that grid and takes them out again when the selection
// changes, and keeps the values in one place for the start path to collect.

#include <nadir/sdk/IReceiver.h>

#include <QGridLayout>
#include <QHash>
#include <QList>
#include <QObject>
#include <QString>
#include <QVariant>

class QWidget;

namespace nadirstation {

class ReceiverOptions : public QObject {
    Q_OBJECT
public:
    // `grid` is the panel's own layout; the rows are appended to it.
    ReceiverOptions(QGridLayout* grid, QObject* parent = nullptr);

    // Shows the fields of this receiver. Called when the Input list changes.
    void setReceiver(const QString& id);
    QString receiverId() const { return receiverId_; }

    bool hasField(const QString& key) const;
    QVariant value(const QString& key) const;
    QString textValue(const QString& key) const;
    void setValue(const QString& key, const QVariant& value);
    // The path of the field declared as a file, whatever the plugin called its key.
    QString filePath() const;

    // Copies every field into the request's extras, which is how a driver receives them.
    void applyTo(nadir::sdk::ReceiverRequest& request) const;

    // Disables the rows while the input runs, the way the hand-written controls were disabled.
    void setRunning(bool running);

signals:
    void changed();

private:
    QVariant stored(const nadir::sdk::DeviceField& field) const;
    void store(const QString& key, const QVariant& value);
    QWidget* makeField(const nadir::sdk::DeviceField& field);
    void rebuild();

    QGridLayout* grid_ = nullptr;
    QString receiverId_;
    QList<nadir::sdk::DeviceField> fields_;
    QHash<QString, QWidget*> widgets_;
    QList<QWidget*> rowWidgets_;
    int firstRow_ = 0;
    bool running_ = false;
};

}  // namespace nadirstation
