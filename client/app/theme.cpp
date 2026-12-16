#include "app/theme.hpp"

#include <QApplication>
#include <QPalette>
#include <QStyle>
#include <QStyleHints>

namespace openspeak::app {
namespace {

struct Colors {
    QColor window, base, button, line, text, quiet, accent, onAccent, selected, onSelected;
};

Colors colorsOf(Theme theme) {
    switch (theme) {
    case Theme::Black:
        return {0x131315, 0x1d1d1f, 0x313135, 0x36363a, 0xededee, 0xa5a5ab, 0xe2e2e6, 0x131314, 0x3d3d42, 0xededee};
    case Theme::NightBlue:
        return {0x0d1424, 0x141d31, 0x1f2d4d, 0x2a3754, 0xe6ebf5, 0xa0aec8, 0x7fb0ff, 0x0a1a35, 0x2a3f6b, 0xe6ebf5};
    case Theme::TealLight:
        return {0xf4f6f6, 0xffffff, 0xe6ecec, 0xd3dada, 0x182122, 0x536163, 0x17646d, 0xffffff, 0x17646d, 0xffffff};
    default:
        return {0x15191a, 0x1e2425, 0x26393b, 0x384142, 0xe8eded, 0xa6b2b2, 0x6cc5cf, 0x0c2326, 0x2f4a4d, 0xe8eded};
    }
}

QPalette paletteOf(const Colors& c) {
    QPalette palette{c.button, c.window};  // Works out the shades of borders.
    palette.setColor(QPalette::Base, c.base);
    palette.setColor(QPalette::AlternateBase, c.window);
    palette.setColor(QPalette::Mid, c.line);
    for (const auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
        palette.setColor(role, c.text);
    palette.setColor(QPalette::PlaceholderText, c.quiet);
    palette.setColor(QPalette::Accent, c.accent);
    palette.setColor(QPalette::Link, c.accent);
    palette.setColor(QPalette::LinkVisited, c.accent);
    palette.setColor(QPalette::Highlight, c.selected);
    palette.setColor(QPalette::HighlightedText, c.onSelected);
    for (const auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText, QPalette::HighlightedText})
        palette.setColor(QPalette::Disabled, role, c.quiet);
    return palette;
}

}  // namespace

bool applyTheme(Theme theme) {
    static auto current = Theme::Native;
    static const auto nativeStyle = QApplication::style()->name();
    if (theme == current)
        return false;
    current = theme;
    // Also colors the title bar. Before the palette, which it would replace.
    QGuiApplication::styleHints()->setColorScheme(theme == Theme::Native      ? Qt::ColorScheme::Unknown
                                                  : theme == Theme::TealLight ? Qt::ColorScheme::Light
                                                                              : Qt::ColorScheme::Dark);
    // The styles of Windows do not take colors from a palette everywhere.
    QApplication::setStyle(theme == Theme::Native ? nativeStyle : QStringLiteral("Fusion"));
    QApplication::setPalette(theme == Theme::Native ? QPalette{} : paletteOf(colorsOf(theme)));
    return true;
}

}  // namespace openspeak::app
