#include "app/share_dialog.hpp"

#include <algorithm>

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QListWidget>
#include <QSettings>
#include <QPushButton>
#include <QVBoxLayout>

#include "app/icons.hpp"

namespace openspeak::app {

ShareDialog::ShareDialog(const QList<ScreenCapture::Source>& sources, QWidget* parent)
    : QDialog{parent}, sources_{sources} {
    setWindowTitle(tr("Share screen"));
    resize(420, 420);

    list_ = new QListWidget;
    list_->setObjectName("sources");
    list_->setAccessibleName(tr("What to share"));
    list_->setIconSize({18, 18});
    list_->setTextElideMode(Qt::ElideMiddle);
    list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    const auto color = palette().color(QPalette::Text);
    for (const auto& source : sources_) {
        auto* item = new QListWidgetItem{source.name, list_};
        item->setToolTip(source.name.toHtmlEscaped());
        item->setIcon(icon(source.screen ? QStringLiteral("screen") : QStringLiteral("window"), color));
    }
    quality_ = new QComboBox;
    quality_->setObjectName("quality");
    quality_->addItem(tr("Text and pictures (15 per second)"), 15);
    quality_->addItem(tr("Videos (30 per second)"), 30);
    quality_->addItem(tr("Games (60 per second)"), 60);
    resolution_ = new QComboBox;
    resolution_->setObjectName("resolution");
    resolution_->addItem(tr("Up to 1080p"), 1080);
    resolution_->addItem(tr("Up to 1440p"), 1440);
    // What was chosen last time.
    const QSettings settings;
    quality_->setCurrentIndex(std::max(0, quality_->findData(settings.value("share/fps", 15).toInt())));
    resolution_->setCurrentIndex(std::max(0, resolution_->findData(settings.value("share/height", 1080).toInt())));
    sound_ = new QCheckBox{tr("Share sound")};
    sound_->setObjectName("shareSound");
    sound_->setToolTip(tr("Of a window, the sound of its program. Of a whole screen, everything your "
                          "computer plays except OpenSpeak."));
    sound_->setChecked(settings.value("share/sound", false).toBool());

    auto* hint = new QLabel{tr("Everybody in your channel can watch, including whoever joins it later. "
                               "Sharing ends when you change the channel.")};
    hint->setWordWrap(true);
    auto* buttons = new QDialogButtonBox;
    auto* confirm = buttons->addButton(tr("Share"), QDialogButtonBox::AcceptRole);
    buttons->addButton(QDialogButtonBox::Cancel)->setText(tr("Cancel"));
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(list_, &QListWidget::itemDoubleClicked, this, &QDialog::accept);
    confirm->setEnabled(!sources_.isEmpty());
    list_->setCurrentRow(sources_.isEmpty() ? -1 : 0);

    auto* form = new QFormLayout;
    form->addRow(tr("Optimize for"), quality_);
    form->addRow(tr("Sharpness"), resolution_);
    form->addRow(QString{}, sound_);
    connect(this, &QDialog::accepted, this, [this] {
        QSettings settings;
        settings.setValue("share/fps", quality_->currentData());
        settings.setValue("share/height", resolution_->currentData());
        settings.setValue("share/sound", sound_->isChecked());
    });
    auto* layout = new QVBoxLayout{this};
    layout->addWidget(list_, 1);
    layout->addLayout(form);
    layout->addWidget(hint);
    layout->addWidget(buttons);
}

ScreenCapture::Source ShareDialog::source() const {
    return sources_.value(list_->currentRow());
}

bool ShareDialog::sound() const { return sound_->isChecked(); }

ScreenEngine::Quality ShareDialog::quality() const {
    ScreenEngine::Quality quality;
    quality.fps = quality_->currentData().toInt();
    // In either orientation, see fromBgra().
    quality.maxHeight = resolution_->currentData().toInt();
    quality.maxWidth = quality.maxHeight * 16 / 9;
    return quality;
}

}  // namespace openspeak::app
