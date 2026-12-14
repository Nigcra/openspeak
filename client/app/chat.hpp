#pragma once

#include <QWidget>

#include <optional>
#include <vector>

#include "app/connection.hpp"

class QLineEdit;
class QTabWidget;
class QTextBrowser;

namespace openspeak::app {

/// What happens in our channel and what people write, with a tab for every person we
/// write with. Nothing is kept after the program ends.
class Chat : public QWidget {
    Q_OBJECT

public:
    explicit Chat(Connection& connection, QWidget* parent = nullptr);

    /// Adds something that happened, without author, to the tab of the channel.
    void addEvent(const QString& text);
    void openConversation(const User& user);
    void clear();

private:
    /// A tab. Every one has its own input, so that nothing half written can end up with
    /// somebody else.
    struct Page {
        QWidget* widget = nullptr;
        QTextBrowser* view = nullptr;
        QLineEdit* input = nullptr;
        QString name;
        std::uint32_t sessionId = 0;  ///< 0 while the person is not connected.
        std::optional<std::uint32_t> accountId;
    };

    Page createPage(const QString& name);
    Page& pageFor(const User& user);
    void show(const TextMessage& message);
    void add(Page& page, const QString& html);
    void setUnread(const QWidget* widget, bool unread);
    void updatePages();
    void send(QWidget* widget);

    Connection& connection_;
    QTabWidget* tabs_;
    std::vector<Page> pages_;  ///< In any order, except that the channel comes first.
};

}  // namespace openspeak::app
