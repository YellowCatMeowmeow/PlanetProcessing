#pragma once
#include <QWidget>
#include <functional>
class CompareView final : public QWidget {
public:
    explicit CompareView(QVariantList rows,bool variants=false);
    std::function<void(bool)> readyChanged;
};
