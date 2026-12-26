// The desktop's own icons, painted from surfaces at any size.
#pragma once
#include "relief.h"
#include <QIcon>
namespace aios {
QStringList iconNames();
bool paintIcon(QPainter *, const QRect &devicePixels, const QString &name, const Theme &);
QImage startLogo(int size);                  // the green cube, on nothing; whole pixels at any size from 16 on
// An icon by name: a file, one of ours, or from the icon theme; a plain window if there is none.
QIcon icon(const QString &name);
// A picture enlarged without smoothing, so that hard edges stay hard.
QIcon crispIcon(const QImage &, int size);
// The mark of AIOS, on Start and in Metro: the PNG that desktop.json names, absolute or in
// one of the places for it; the one that came with the shell if that cannot be used.
QIcon markIcon(const QString &configured, int size);
}
