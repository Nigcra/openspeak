#pragma once

#include <QTimer>
#include <QWidget>

#include "app/connection.hpp"

class QLabel;
class QMenu;
class QPlainTextEdit;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace openspeak::app {

/// Channels, people and what happens on the server we are connected to.
class ServerPage : public QWidget {
    Q_OBJECT

public:
    ServerPage(Connection& connection, Audio& audio, QWidget* parent = nullptr);

    void setTransmitHint(const QString& hint);
    void log(const QString& text);
    void clear();
    /// Adds what can be done with a channel, a person or, without item, the server.
    void fillMenu(QMenu& menu, const QTreeWidgetItem* item);

Q_SIGNALS:
    void settingsRequested();

protected:
    void changeEvent(QEvent* event) override;

private:
    void rebuildTree();
    void updateState();
    void updateSpeaking();
    void updateUserItem(QTreeWidgetItem* item, const User& user, bool speaking);
    void fillChannelMenu(QMenu& menu, std::uint32_t id);
    void fillUserMenu(QMenu& menu, const User& user);
    void askForChannel();
    void askToKick(const User& user);
    void askToBan(const User& user);
    void joinSelected(QTreeWidgetItem* item);
    QString channelName(std::uint32_t id) const;

    Connection& connection_;
    Audio& audio_;
    QLabel* title_;
    QLabel* status_;
    QTreeWidget* tree_;
    QPlainTextEdit* log_;
    QLabel* hint_;
    QPushButton* microphone_;
    QPushButton* sound_;
    QPushButton* settings_;
    QPushButton* disconnect_;
    QTimer speakingTimer_;
    QHash<std::uint32_t, QTreeWidgetItem*> userItems_;
};

}  // namespace openspeak::app
