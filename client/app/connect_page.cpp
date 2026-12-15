#include "app/connect_page.hpp"

#include <QCheckBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

#include "app/icons.hpp"

namespace openspeak::app {

ConnectPage::ConnectPage(const Settings& settings, QWidget* parent)
    : QWidget{parent}, caFile_{settings.server.caFile} {
    auto* title = new QLabel{tr("Connect to a server")};
    auto font = title->font();
    font.setPointSizeF(font.pointSizeF() * 1.6);
    title->setFont(font);

    host_ = new QLineEdit{settings.server.host};
    host_->setPlaceholderText(tr("voice.example.org"));
    host_->setObjectName("host");
    nickname_ = new QLineEdit{settings.nickname};
    nickname_->setMaxLength(32);
    nickname_->setObjectName("nickname");
    password_ = new QLineEdit;
    password_->setEchoMode(QLineEdit::Password);
    password_->setObjectName("password");

    account_ = new QCheckBox{tr("I have an account on this server")};
    account_->setChecked(settings.account);
    account_->setObjectName("account");

    encrypted_ = new QCheckBox{tr("Encrypted connection")};
    encrypted_->setChecked(settings.server.encrypted);
    encrypted_->setObjectName("encrypted");
    hint_ = new QLabel;
    hint_->setWordWrap(true);

    certificate_ = new QLabel;
    certificate_->setTextFormat(Qt::PlainText);
    chooseCertificate_ = new QPushButton{tr("Choose certificate…")};
    chooseCertificate_->setToolTip(tr("Only for servers that use a self-signed certificate"));
    clearCertificate_ = new QPushButton{tr("Remove")};
    auto* certificateRow = new QHBoxLayout;
    certificateRow->addWidget(certificate_, 1);
    certificateRow->addWidget(chooseCertificate_);
    certificateRow->addWidget(clearCertificate_);

    form_ = new QWidget;
    auto* form = new QFormLayout{form_};
    form->setContentsMargins({});
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    form->addRow(tr("&Address"), host_);
    form->addRow(tr("&Nickname"), nickname_);
    form->addRow(tr("&Password"), password_);
    form->addRow(QString{}, account_);
    form->addRow(QString{}, encrypted_);
    form->addRow(QString{}, hint_);
    form->addRow(tr("Certificate"), certificateRow);

    error_ = new QLabel;
    error_->setObjectName("error");
    error_->setTextFormat(Qt::PlainText);
    error_->setWordWrap(true);
    error_->hide();

    button_ = new QPushButton;
    button_->setObjectName("connect");
    button_->setAutoDefault(true);
    button_->setDefault(true);

    // Devices and the log folder, also before the first connection.
    auto* openSettings = new QPushButton{tr("Settings")};
    openSettings->setObjectName("settings");
    openSettings->setAutoDefault(false);
    connect(openSettings, &QPushButton::clicked, this, &ConnectPage::settingsRequested);
    auto* buttons = new QHBoxLayout;
    buttons->addWidget(openSettings);
    buttons->addStretch();
    buttons->addWidget(button_);

    auto* column = new QWidget;
    column->setMaximumWidth(460);
    auto* layout = new QVBoxLayout{column};
    layout->setSpacing(14);
    layout->addStretch(1);
    layout->addWidget(title);
    layout->addWidget(form_);
    layout->addWidget(error_);
    layout->addLayout(buttons);
    layout->addStretch(2);

    auto* outer = new QHBoxLayout{this};
    outer->setContentsMargins(24, 24, 24, 24);
    outer->addStretch(1);
    outer->addWidget(column, 100);
    outer->addStretch(1);

    connect(button_, &QPushButton::clicked, this, &ConnectPage::submit);
    for (auto* edit : {host_, nickname_, password_})
        connect(edit, &QLineEdit::returnPressed, this, &ConnectPage::submit);
    connect(host_, &QLineEdit::textChanged, this, &ConnectPage::updateHints);
    connect(encrypted_, &QCheckBox::toggled, this, &ConnectPage::updateHints);
    connect(account_, &QCheckBox::toggled, this, &ConnectPage::updateHints);
    connect(chooseCertificate_, &QPushButton::clicked, this, &ConnectPage::chooseCertificate);
    connect(clearCertificate_, &QPushButton::clicked, this, [this] {
        caFile_.clear();
        updateHints();
    });
    setConnecting(false);
    updateHints();
    (host_->text().isEmpty() ? host_ : nickname_->text().isEmpty() ? nickname_ : password_)->setFocus();
}

ServerAddress ConnectPage::server() const {
    return {host_->text().trimmed(), encrypted_->isChecked(), caFile_};
}
QString ConnectPage::nickname() const { return nickname_->text().trimmed(); }
QString ConnectPage::password() const { return password_->text(); }
bool ConnectPage::account() const { return account_->isChecked(); }

void ConnectPage::setConnecting(bool connecting) {
    connecting_ = connecting;
    form_->setEnabled(!connecting);
    button_->setText(connecting ? tr("Cancel") : tr("Connect"));
    if (connecting)
        error_->hide();
}

void ConnectPage::showError(const QString& message) {
    auto palette = error_->palette();
    palette.setColor(QPalette::WindowText, warningColor());
    error_->setPalette(palette);
    error_->setText(message);
    error_->setVisible(!message.isEmpty());
}

void ConnectPage::submit() {
    if (connecting_) {
        Q_EMIT cancelRequested();
    } else if (server().url().isEmpty()) {
        showError(tr("Enter the address of a server, for example voice.example.org or "
                     "192.168.1.10:9870."));
        host_->setFocus();
    } else if (nickname().isEmpty()) {
        showError(tr("Enter the name that others will see."));
        nickname_->setFocus();
    } else if (account() && password().isEmpty()) {
        showError(tr("Enter the password of your account."));
        password_->setFocus();
    } else {
        Q_EMIT connectRequested();
    }
}

void ConnectPage::updateHints() {
    password_->setPlaceholderText(account() ? tr("Password of your account")
                                            : tr("Only if the server has one"));
    const bool encrypted = encrypted_->isChecked();
    hint_->setVisible(!encrypted && !server().isLocal());
    hint_->setText(tr("Without encryption, others on the network can read the password and listen "
                      "in. Use this only in networks you trust."));
    certificate_->setText(caFile_.isEmpty() ? tr("Publicly trusted") : QFileInfo{caFile_}.fileName());
    certificate_->setToolTip({});
    for (QWidget* widget : std::initializer_list<QWidget*>{certificate_, chooseCertificate_})
        widget->setEnabled(encrypted);
    clearCertificate_->setVisible(encrypted && !caFile_.isEmpty());
}

void ConnectPage::chooseCertificate() {
    const auto file = QFileDialog::getOpenFileName(this, tr("Certificate of the server"), caFile_,
                                                   tr("Certificates (*.pem *.crt *.cer)"));
    if (file.isEmpty())
        return;
    caFile_ = file;
    updateHints();
}

}  // namespace openspeak::app
