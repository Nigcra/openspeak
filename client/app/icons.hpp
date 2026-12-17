#pragma once

#include <QColor>
#include <QIcon>
#include <QImage>

namespace openspeak::app {

/// One of the line icons in app/icons, drawn in the given color.
QIcon icon(const QString& name, const QColor& color);

/// A picture, such as that of a channel. `faded` for something one cannot use.
QIcon pictureIcon(const QImage& picture, bool faded);

/// Status colors that are readable on the current light or dark background.
QColor speakingColor();
QColor whisperColor();
QColor warningColor();
/// Between good and bad, as for a connection that loses some packets.
QColor cautionColor();

}  // namespace openspeak::app
