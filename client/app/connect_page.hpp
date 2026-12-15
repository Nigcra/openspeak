#pragma once

#include <QWidget>

#include "app/settings.hpp"

class QCheckBox;
class QLabel;
class QLineEdit;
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
    /// Whether nickname and password are those of an account.
    bool account() const;

    void setConnecting(bool connecting);
    void showError(const QString& message);

Q_SIGNALS:
    void connectRequested();
    void cancelRequested();
    void settingsRequested();

private:
    void submit();
    void updateHints();
    void chooseCertificate();

    QLineEdit* host_;
    QLineEdit* nickname_;
    QLineEdit* password_;
    QCheckBox* account_;
    QCheckBox* encrypted_;
    QLabel* hint_;
    QLabel* certificate_;
    QPushButton* chooseCertificate_;
    QPushButton* clearCertificate_;
    QLabel* error_;
    QPushButton* button_;
    QWidget* form_;
    QString caFile_;
    bool connecting_ = false;
};

}  // namespace openspeak::app
