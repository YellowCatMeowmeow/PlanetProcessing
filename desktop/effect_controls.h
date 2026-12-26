#pragma once
#include <QtCore/Qt>
#include <QVariantMap>

inline constexpr int effectLabelRole=Qt::UserRole+24;
class DropList;
class QPushButton;
class QCheckBox;
class QListWidgetItem;
struct Tool;

void describeEffectStep(QListWidgetItem*,const Tool&,const QVariantMap& values,bool includeOutput=false);

// Both effect stacks use distinct row IDs even when the same tool appears twice.
QPushButton* attachEffectControls(DropList* list,int idRole,QPushButton* up,QPushButton* down,
                                  QPushButton* remove,QCheckBox* bypass=nullptr);
