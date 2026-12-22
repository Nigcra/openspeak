#include "app/message_input.hpp"

#include <QAbstractTextDocumentLayout>
#include <QDragEnterEvent>
#include <QKeyEvent>
#include <QMimeData>
#include <QTextDocument>
#include <QUrl>

#include <algorithm>
#include <cmath>

namespace openspeak::app {
namespace {

constexpr int kMostLines = 6;

/// Files and folders of this computer; empty if there is anything else among them.
QStringList localFiles(const QMimeData& data) {
    QStringList paths;
    for (const auto& url : data.urls()) {
        if (!url.isLocalFile())
            return {};
        paths << url.toLocalFile();
    }
    return paths;
}

}  // namespace

MessageInput::MessageInput(QWidget* parent) : QPlainTextEdit{parent} {
    setTabChangesFocus(true);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    document()->setDocumentMargin(5);
    connect(document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged, this, &MessageInput::fit);
    fit();
}

void MessageInput::setHint(const QString& hint) {
    hint_ = hint;
    fitHint();
}

void MessageInput::fitHint() {
    // It would go on in a second line, for which there is no room.
    const int room = viewport()->width() - static_cast<int>(std::ceil(2 * document()->documentMargin())) - 1;
    const auto shown = fontMetrics().elidedText(hint_, Qt::ElideRight, std::max(0, room));
    if (shown != placeholderText())
        setPlaceholderText(shown);
}

void MessageInput::fit() {
    // The size of a plain text document is in lines, including those that were wrapped.
    const int lines = std::max(1, static_cast<int>(std::ceil(document()->size().height())));
    const int shown = std::min(lines, kMostLines);
    setVerticalScrollBarPolicy(lines > kMostLines ? Qt::ScrollBarAsNeeded : Qt::ScrollBarAlwaysOff);
    // One pixel more, or the last line counts as cut off and everything can be scrolled.
    const int height = 1 + static_cast<int>(std::ceil(shown * QFontMetricsF{font()}.lineSpacing() +
                                                  2 * document()->documentMargin())) +
                       2 * frameWidth();
    if (height != minimumHeight() || height != maximumHeight())
        setFixedHeight(height);
}

void MessageInput::keyPressEvent(QKeyEvent* event) {
    if (event->key() != Qt::Key_Return && event->key() != Qt::Key_Enter) {
        QPlainTextEdit::keyPressEvent(event);
        return;
    }
    if (event->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier)) {
        textCursor().insertBlock();
        ensureCursorVisible();
    } else if (!event->isAutoRepeat()) {
        Q_EMIT submitted();
    }
    event->accept();
}

void MessageInput::changeEvent(QEvent* event) {
    QPlainTextEdit::changeEvent(event);
    if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange) {
        fit();
        fitHint();
    }
}

void MessageInput::resizeEvent(QResizeEvent* event) {
    QPlainTextEdit::resizeEvent(event);
    fit();
    fitHint();
}

void MessageInput::dragEnterEvent(QDragEnterEvent* event) {
    // Files are for the chat around this, which knows whether they may be sent.
    if (event->mimeData()->hasUrls())
        event->ignore();
    else
        QPlainTextEdit::dragEnterEvent(event);
}

bool MessageInput::canInsertFromMimeData(const QMimeData* source) const {
    return source->hasText() || source->hasImage() || !localFiles(*source).isEmpty();
}

void MessageInput::insertFromMimeData(const QMimeData* source) {
    if (const auto files = localFiles(*source); !files.isEmpty()) {
        Q_EMIT filesPasted(files);
        return;
    }
    // Programs such as Excel offer a picture of the text as well: the text is what is meant.
    if (!source->hasFormat(QStringLiteral("text/plain")) && source->hasImage()) {
        if (const auto image = qvariant_cast<QImage>(source->imageData()); !image.isNull())
            Q_EMIT imagePasted(image);
        return;
    }
    if (source->hasText()) {
        textCursor().insertText(source->text());
        ensureCursorVisible();
    }
}

}  // namespace openspeak::app
