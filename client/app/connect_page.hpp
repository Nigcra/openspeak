#pragma once

#include <QWidget>

#include "app/settings.hpp"

class QCheckBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;

namespace openspeak::app {

/// The form shown while there is no connection.
class ConnectPage : public QWidget {
    Q_OBJECT

public:
    explicit ConnectPage(const Settings& settings, QWidget* parent = nullptr);

    ServerAddress server() const;
    QString nickname() const;
    QString password() const;

    /// Puts this address into the fields, as if it had been chosen in the list.
    void setServer(const ServerAddress& address);
    void setConnecting(bool connecting);
    void showError(const QString& message);
    /// Favorites first, then those used last.
    void setServers(const QList<SavedServer>& servers);
    const QList<SavedServer>& servers() const { return servers_; }

Q_SIGNALS:
    void connectRequested();
    void cancelRequested();
    void settingsRequested();
    /// The user changed the list: a favorite, a name, or one less.
    void serversChanged(const QList<openspeak::app::SavedServer>& servers);

private:
    void submit();
    void updateHints();
    void chooseCertificate();
    /// Puts the address of the chosen server into the fields.
    void choose(int row);
    void toggleFavorite();
    void removeServer();
    void updateServerButtons();

    QLineEdit* host_;
    QLineEdit* nickname_;
    QLineEdit* password_;
    QCheckBox* encrypted_;
    QLabel* hint_;
    QLabel* certificate_;
    QPushButton* chooseCertificate_;
    QPushButton* clearCertificate_;
    QLabel* error_;
    QPushButton* button_;
    QWidget* form_;
    QListWidget* list_;
    QPushButton* favorite_;
    QPushButton* remove_;
    QWidget* serverBox_;
    QList<SavedServer> servers_;
    QString caFile_;
    bool connecting_ = false;
};

}  // namespace openspeak::app
