#pragma once
#include <QWidget>
class Workspace;
class HistogramInspectorDock final : public QWidget {
public:
    explicit HistogramInspectorDock(Workspace&);
};
