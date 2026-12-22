#pragma once

#include <QDialog>

#include <optional>

#include "app/screen_capture.hpp"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QListWidget;

namespace openspeak::app {

/// Asks what to share, and how.
class ShareDialog : public QDialog {
    Q_OBJECT

public:
    /// `serverKbps` is the most the server allows us to send, which is the most to choose.
    /// `current` is what is being shared already, if this is about changing it.
    ShareDialog(const QList<ScreenCapture::Source>& sources, int serverKbps, QWidget* parent = nullptr,
                const std::optional<ScreenCapture::Source>& current = {});

    /// What was chosen the last time, for sharing without asking.
    static ScreenEngine::Quality rememberedQuality(int serverKbps);
    static bool rememberedSound();

    ScreenCapture::Source source() const;
    ScreenEngine::Quality quality() const;
    /// Whether to share the sound as well.
    bool sound() const;

private:
    QList<ScreenCapture::Source> sources_;
    QListWidget* list_;
    QComboBox* quality_;
    QComboBox* resolution_;
    QDoubleSpinBox* bitrate_;
    int serverKbps_;
    QCheckBox* sound_;
};

}  // namespace openspeak::app
