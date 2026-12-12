#pragma once
#include <QWidget>
class Workspace;
class HistoryDock final : public QWidget {
public:
    explicit HistoryDock(Workspace&);
};
