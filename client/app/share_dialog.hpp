#pragma once

#include <QDialog>

#include "app/screen_capture.hpp"

class QComboBox;
class QListWidget;

namespace openspeak::app {

/// Asks what to share, and how.
class ShareDialog : public QDialog {
    Q_OBJECT

public:
    explicit ShareDialog(const QList<ScreenCapture::Source>& sources, QWidget* parent = nullptr);

    ScreenCapture::Source source() const;
    ScreenEngine::Quality quality() const;

private:
    QList<ScreenCapture::Source> sources_;
    QListWidget* list_;
    QComboBox* quality_;
    QComboBox* resolution_;
};

}  // namespace openspeak::app
