#pragma once
#include <QtCore/Qt>

inline constexpr int effectLabelRole=Qt::UserRole+24;
class DropList;
class QPushButton;
class QCheckBox;

// Both effect stacks use distinct row IDs even when the same tool appears twice.
QPushButton* attachEffectControls(DropList* list,int idRole,QPushButton* up,QPushButton* down,
                                  QPushButton* remove,QCheckBox* bypass=nullptr);
