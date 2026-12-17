#include "app/icons.hpp"

#include <QApplication>
#include <QFile>
#include <QHash>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QSvgRenderer>

namespace openspeak::app {
namespace {

bool darkBackground() { return QApplication::palette().color(QPalette::Base).lightness() < 128; }

}  // namespace

QIcon icon(const QString& name, const QColor& color) {
    static QHash<QString, QIcon> cache;
    const auto key = name + color.name(QColor::HexArgb);
    if (const auto it = cache.constFind(key); it != cache.constEnd())
        return *it;

    QFile file{QStringLiteral(":/icons/%1.svg").arg(name)};
    if (!file.open(QIODevice::ReadOnly))
        return {};
    auto source = file.readAll();
    source.replace("currentColor", color.name().toUtf8());
    QSvgRenderer renderer{source};
    QIcon result;
    for (const int size : {16, 20, 24, 32, 40, 48}) {
        QPixmap pixmap{size, size};
        pixmap.fill(Qt::transparent);
        QPainter painter{&pixmap};
        renderer.render(&painter);
        painter.end();
        result.addPixmap(pixmap);
    }
    cache.insert(key, result);
    return result;
}

QIcon pictureIcon(const QImage& picture, bool faded) {
    QPixmap pixmap{picture.size()};
    pixmap.fill(Qt::transparent);
    QPainter painter{&pixmap};
    if (faded)
        painter.setOpacity(0.4);
    painter.drawImage(0, 0, picture);
    painter.end();
    QIcon result{pixmap};
    // Otherwise it would be tinted where the entry is selected.
    result.addPixmap(pixmap, QIcon::Selected);
    return result;
}

QColor speakingColor() { return darkBackground() ? QColor{0x3d, 0xd6, 0x8c} : QColor{0x0b, 0x7a, 0x4b}; }
QColor whisperColor() { return darkBackground() ? QColor{0xc4, 0xa7, 0xff} : QColor{0x6d, 0x3f, 0xc4}; }
QColor cautionColor() { return darkBackground() ? QColor{0xf2, 0xc1, 0x4e} : QColor{0x8a, 0x5a, 0x00}; }
QColor warningColor() { return darkBackground() ? QColor{0xff, 0x8f, 0x80} : QColor{0xb3, 0x26, 0x1e}; }

}  // namespace openspeak::app
