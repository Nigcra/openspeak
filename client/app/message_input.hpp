#pragma once

#include <QImage>
#include <QPlainTextEdit>
#include <QStringList>
#include <QTextBlock>

namespace openspeak::app {

/// Where messages are written: the enter key sends, with shift it begins a new line. As high as
/// what is in it, up to a few lines. Files and pictures that are pasted are not text and only
/// reported.
class MessageInput : public QPlainTextEdit {
    Q_OBJECT

public:
    explicit MessageInput(QWidget* parent = nullptr);
    /// Shown while nothing is written, shortened to one line.
    void setHint(const QString& hint);

    QString text() const { return toPlainText(); }
    void setText(const QString& text) { setPlainText(text); }
    /// 0 unless the beginning is scrolled away.
    int firstLineShown() const { return firstVisibleBlock().blockNumber(); }

Q_SIGNALS:
    void submitted();
    void filesPasted(const QStringList& paths);
    void imagePasted(const QImage& image);

protected:
    void keyPressEvent(QKeyEvent* event) override;
    void changeEvent(QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    bool canInsertFromMimeData(const QMimeData* source) const override;
    void insertFromMimeData(const QMimeData* source) override;

private:
    void fit();
    void fitHint();

    QString hint_;
};

}  // namespace openspeak::app
