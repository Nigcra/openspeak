#include "app/share_dialog.hpp"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QListWidget>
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
    quality_->addItem(tr("Videos and games (30 per second)"), 30);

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
    auto* layout = new QVBoxLayout{this};
    layout->addWidget(list_, 1);
    layout->addLayout(form);
    layout->addWidget(hint);
    layout->addWidget(buttons);
}

ScreenCapture::Source ShareDialog::source() const {
    return sources_.value(list_->currentRow());
}

ScreenEngine::Quality ShareDialog::quality() const {
    ScreenEngine::Quality quality;
    quality.fps = quality_->currentData().toInt();
    return quality;
}

}  // namespace openspeak::app
