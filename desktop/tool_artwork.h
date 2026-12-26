#pragma once
#include <QColor>
#include <QString>
class QPainter;

// The registry sets up a 48 x 48 logical canvas for all built-in and user-defined icons.
bool paintToolArtwork(QPainter& painter,const QString& id,QColor accent,bool night);
