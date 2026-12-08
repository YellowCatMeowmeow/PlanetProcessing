#pragma once

#include <QIcon>
#include <QPalette>

enum class WorkspaceIcon {
    Open, Sequence, Save, Undo, Redo, Sidebar, Tile, Sun, Moon, Search, Image, Tool, Folder,
    Close, Maximize, Restore, Shade, Unshade
};

QIcon workspaceSymbol(WorkspaceIcon, QPalette::ColorRole role = QPalette::WindowText);
