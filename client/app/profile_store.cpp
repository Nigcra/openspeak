#include "app/profile_store.hpp"

#include <QCoreApplication>
#include <QFile>
#include <QFileDialog>
#include <QInputDialog>
#include <QMessageBox>
#include <QSettings>
#include <QStandardPaths>

#include <algorithm>

#include "app/secrets.hpp"
#include "core/log.hpp"

namespace openspeak::app {
namespace {

/// lupdate files texts outside of classes under the namespace.
QString tr(const char* text) { return QCoreApplication::translate("openspeak::app", text); }

QString defaultName() {
    const auto user = qEnvironmentVariable("USERNAME", qEnvironmentVariable("USER"));
    return user.trimmed().left(32);
}

}  // namespace

std::optional<Profile> loadProfile() {
    const QSettings store;
    const auto sealed = QByteArray::fromBase64(store.value(QStringLiteral("profile/secret")).toByteArray());
    if (sealed.isEmpty())
        return std::nullopt;
    const auto secret = unprotect(sealed);
    if (secret.size() != 32) {
        log::warning("the saved profile cannot be read, for example as it comes from another Windows user");
        return std::nullopt;
    }
    Profile profile;
    std::copy(secret.begin(), secret.end(), profile.secret.begin());
    profile.name = store.value(QStringLiteral("profile/name")).toString().toStdString();
    return profile;
}

void saveProfile(const Profile& profile) {
    QSettings store;
    const QByteArray secret{reinterpret_cast<const char*>(profile.secret.data()),
                            static_cast<qsizetype>(profile.secret.size())};
    store.setValue(QStringLiteral("profile/secret"), protect(secret).toBase64());
    store.setValue(QStringLiteral("profile/name"), QString::fromStdString(profile.name));
}

Profile ensureProfile(QWidget* parent) {
    if (auto profile = loadProfile())
        return *profile;
    bool ok = false;
    auto name = QInputDialog::getText(parent, tr("Welcome to OpenSpeak"),
                                      tr("Which name should others see? You can change it for every server.\n\n"
                                         "OpenSpeak creates a profile for you on this computer. Servers recognize "
                                         "you by it, without a password."),
                                      QLineEdit::Normal, defaultName(), &ok)
                    .trimmed()
                    .left(32);
    if (name.isEmpty())
        name = defaultName().isEmpty() ? QStringLiteral("Guest") : defaultName();
    auto profile = Profile::create(name.toStdString());
    saveProfile(profile);
    log::info("created a new profile");
    return profile;
}

bool exportProfileTo(QWidget* parent, const Profile& profile) {
    bool ok = false;
    const auto password =
        QInputDialog::getText(parent, tr("Export profile"),
                              tr("Choose a password for the file. You need it to import the profile on "
                                 "another computer. Whoever has the file and the password can be you."),
                              QLineEdit::Password, {}, &ok);
    if (!ok)
        return false;
    if (password.size() < 8) {
        QMessageBox::warning(parent, tr("Export profile"), tr("The password needs at least 8 characters."));
        return false;
    }
    const auto again = QInputDialog::getText(parent, tr("Export profile"), tr("Enter the password again."),
                                             QLineEdit::Password, {}, &ok);
    if (!ok)
        return false;
    if (again != password) {
        QMessageBox::warning(parent, tr("Export profile"), tr("The passwords differ."));
        return false;
    }
    const auto folder = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const auto path = QFileDialog::getSaveFileName(parent, tr("Export profile"),
                                                   folder + QStringLiteral("/OpenSpeak profile.ospprofile"),
                                                   tr("OpenSpeak profile (*.ospprofile)"));
    if (path.isEmpty())
        return false;
    QFile file{path};
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
        file.write(QByteArray::fromStdString(exportProfile(profile, password.toStdString()))) < 0) {
        QMessageBox::warning(parent, tr("Export profile"), tr("The file cannot be written."));
        return false;
    }
    log::info("exported the profile");
    return true;
}

std::optional<Profile> importProfileFrom(QWidget* parent) {
    const auto folder = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const auto path = QFileDialog::getOpenFileName(parent, tr("Import profile"), folder,
                                                   tr("OpenSpeak profile (*.ospprofile)"));
    if (path.isEmpty())
        return std::nullopt;
    QFile file{path};
    if (!file.open(QIODevice::ReadOnly) || file.size() > 64 * 1024) {
        QMessageBox::warning(parent, tr("Import profile"), tr("The file cannot be read."));
        return std::nullopt;
    }
    const auto text = file.readAll().toStdString();
    bool ok = false;
    const auto password = QInputDialog::getText(parent, tr("Import profile"), tr("Password of the file:"),
                                                QLineEdit::Password, {}, &ok);
    if (!ok)
        return std::nullopt;
    auto profile = importProfile(text, password.toStdString());
    if (!profile)
        QMessageBox::warning(parent, tr("Import profile"),
                             tr("This is no OpenSpeak profile, or the password is wrong."));
    return profile;
}

}  // namespace openspeak::app
