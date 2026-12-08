#pragma once
#include <QSize>
class QApplication;
class QFont;
enum class WorkspaceTheme { Dark, Light };
void initializeWorkspaceAppearance(QApplication& app, WorkspaceTheme theme = WorkspaceTheme::Dark);
void applyWorkspaceTheme(QApplication& app, WorkspaceTheme theme);
void applyWorkspaceFont(QApplication& app, const QFont& font);
WorkspaceTheme currentWorkspaceTheme();
int automaticWorkspaceFontPixels(QSize available);
