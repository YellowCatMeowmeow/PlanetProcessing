#pragma once
#include <QWidget>
#include <QVariantList>
#include <functional>
class QFormLayout;
class QVBoxLayout;
class QLabel;
class QPushButton;
class QListWidget;
class QPlainTextEdit;
class ToolIconRegistry;
class PreviewClient;
class ScriptPicture;
class FileScriptPanel final:public QWidget {
public:
    FileScriptPanel(QWidget* parent,ToolIconRegistry*,PreviewClient*,bool json);
    void read(const QString& path);
    QFormLayout* files;
    QVBoxLayout* effects;
    ScriptPicture* picture;
    std::function<void(QVariantList)> previewPrefix;
private:
    const bool json;
    ToolIconRegistry* registry;
    QLabel* status;
    QListWidget* steps;
    QPlainTextEdit* text;
    QPushButton* prefix;
    QVariantList entries;
};
