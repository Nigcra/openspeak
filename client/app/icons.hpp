#pragma once

#include <QColor>
#include <QIcon>

namespace openspeak::app {

/// One of the line icons in app/icons, drawn in the given color.
QIcon icon(const QString& name, const QColor& color);

/// Status colors that are readable on the current light or dark background.
QColor speakingColor();
QColor whisperColor();
QColor warningColor();

}  // namespace openspeak::app
