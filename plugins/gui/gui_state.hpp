#pragma once
#include "radapter/radapter.hpp"
#include <QPointer>
#include <QString>
#include <QVariant>
#include <QVariantList>
#include <vector>

class QObject;
class QQuickItem;

namespace radapter::gui {

struct InstanceGuiState {
    QPointer<QObject> recordFilter;
    // non-window QQuickItem roots from QML{} workers with an Item-rooted QML
    // file; QML_Tester searches these when there is no QQuickWindow
    std::vector<QPointer<QQuickItem>> items;
};

InstanceGuiState& GuiState(Instance* inst);

void StartRecording(Instance* inst);
QVariantList StopRecording(Instance* inst);
void RecordNote(Instance* inst, QVariant const& data);
void ReplayFile(QString const& path, double speed);

void RegisterQmlWorker(Instance* inst);
void RegisterQmlTester(Instance* inst);

}
