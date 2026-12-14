#include "app/chat.hpp"

#include <QApplication>
#include <QDesktopServices>
#include <QLineEdit>
#include <QRegularExpression>
#include <QTabBar>
#include <QTabWidget>
#include <QTextBrowser>
#include <QTextDocument>
#include <QTime>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

namespace openspeak::app {
namespace {

constexpr int kMaxLength = 2000;  // Of the server.
constexpr int kMaxLines = 1000;

QString escaped(const QString& text) {
    auto html = text.toHtmlEscaped();
    return html.replace(u'\n', QStringLiteral("<br>"));
}

QString tabTitle(const QString& name) {
    // An ampersand would underline the next letter.
    return QString{name}.replace(u'&', QStringLiteral("&&"));
}

/// Other people's text must not be able to add formatting. Only web addresses become
/// links, and always show where they lead.
QString messageHtml(const QString& text) {
    static const QRegularExpression address{QStringLiteral(R"(\bhttps?://[^\s<>"]*[^\s<>".,;:!?')\]])"),
                                            QRegularExpression::CaseInsensitiveOption};
    QString html;
    qsizetype done = 0;
    for (const auto& match : address.globalMatch(text)) {
        const auto link = match.captured().toHtmlEscaped();
        html += escaped(text.sliced(done, match.capturedStart() - done)) +
                QStringLiteral("<a href=\"%1\">%1</a>").arg(link);
        done = match.capturedEnd();
    }
    return html + escaped(text.sliced(done));
}

}  // namespace

Chat::Chat(Connection& connection, QWidget* parent)
    : QWidget{parent}, connection_{connection}, tabs_{new QTabWidget} {
    tabs_->setObjectName("conversations");
    tabs_->setDocumentMode(true);
    tabs_->setTabsClosable(true);
    tabs_->setElideMode(Qt::ElideRight);
    auto* layout = new QVBoxLayout{this};
    layout->setContentsMargins({});
    layout->addWidget(tabs_);

    pages_.push_back(createPage(tr("Channel")));
    pages_.front().view->setObjectName("log");
    pages_.front().input->setObjectName("message");
    // The channel cannot be closed.
    for (const auto side : {QTabBar::LeftSide, QTabBar::RightSide})
        tabs_->tabBar()->setTabButton(0, side, nullptr);

    connect(tabs_, &QTabWidget::currentChanged, this,
            [this] { setUnread(tabs_->currentWidget(), false); });
    connect(tabs_, &QTabWidget::tabCloseRequested, this, [this](int index) {
        auto* widget = tabs_->widget(index);
        if (widget == pages_.front().widget)
            return;
        tabs_->removeTab(index);
        std::erase_if(pages_, [widget](const Page& page) { return page.widget == widget; });
        widget->deleteLater();
    });
    connect(&connection_, &Connection::messageReceived, this, &Chat::show);
    connect(&connection_, &Connection::stateChanged, this, &Chat::updatePages);
    connect(&connection_, &Connection::serverChanged, this, &Chat::updatePages);
    updatePages();
}

void Chat::addEvent(const QString& text) {
    add(pages_.front(), QStringLiteral("<i>%1</i>").arg(escaped(text)));
}

void Chat::openConversation(const User& user) {
    auto& page = pageFor(user);
    tabs_->setCurrentWidget(page.widget);
    page.input->setFocus();
}

void Chat::clear() {
    while (pages_.size() > 1) {
        tabs_->removeTab(tabs_->indexOf(pages_.back().widget));
        pages_.back().widget->deleteLater();
        pages_.pop_back();
    }
    pages_.front().view->clear();
    pages_.front().input->clear();
    setUnread(pages_.front().widget, false);
}

Chat::Page Chat::createPage(const QString& name) {
    Page page;
    page.name = name;
    page.widget = new QWidget;
    page.view = new QTextBrowser;
    page.view->setAccessibleName(tr("Messages"));
    page.view->document()->setMaximumBlockCount(kMaxLines);
    page.view->setOpenLinks(false);
    connect(page.view, &QTextBrowser::anchorClicked, this, [](const QUrl& url) {
        if (url.scheme() == QStringLiteral("https") || url.scheme() == QStringLiteral("http"))
            QDesktopServices::openUrl(url);
    });
    page.input = new QLineEdit;
    page.input->setMaxLength(kMaxLength);
    page.input->setAccessibleName(tr("Message"));
    connect(page.input, &QLineEdit::returnPressed, this,
            [this, widget = page.widget] { send(widget); });

    auto* layout = new QVBoxLayout{page.widget};
    layout->setContentsMargins(0, 4, 0, 0);
    layout->setSpacing(4);
    layout->addWidget(page.view, 1);
    layout->addWidget(page.input);
    tabs_->addTab(page.widget, tabTitle(name));
    return page;
}

Chat::Page& Chat::pageFor(const User& user) {
    const auto found = std::find_if(pages_.begin() + 1, pages_.end(), [&](const Page& page) {
        return page.sessionId == user.sessionId;
    });
    if (found != pages_.end())
        return *found;
    auto page = createPage(QString::fromStdString(user.nickname));
    page.sessionId = user.sessionId;
    page.accountId = user.accountId;
    pages_.push_back(std::move(page));
    updatePages();
    return pages_.back();
}

void Chat::show(const TextMessage& message) {
    const auto& users = connection_.server().users;
    const auto author = users.find(message.from);
    if (author == users.end())
        return;
    const bool own = message.from == connection_.server().ownSessionId;
    auto* page = &pages_.front();
    if (message.to) {
        const auto other = own ? users.find(*message.to) : author;
        if (other == users.end())
            return;
        page = &pageFor(other->second);
    }
    add(*page, QStringLiteral("<b>%1:</b> %2")
                   .arg(QString::fromStdString(author->second.nickname).toHtmlEscaped(),
                        messageHtml(QString::fromStdString(message.text))));
    if (own)
        return;
    if (page->widget != tabs_->currentWidget())
        setUnread(page->widget, true);
    if (message.to)
        QApplication::alert(window());  // Does nothing if we are in front.
}

void Chat::add(Page& page, const QString& html) {
    // Only scrolls if the newest line was visible before.
    page.view->append(QStringLiteral("<span style=\"white-space: pre-wrap\">%1&nbsp; %2</span>")
                          .arg(QTime::currentTime().toString(QStringLiteral("HH:mm")), html));
}

void Chat::setUnread(const QWidget* widget, bool unread) {
    for (const auto& page : pages_)
        if (page.widget == widget)
            tabs_->setTabText(tabs_->indexOf(page.widget),
                              (unread ? QStringLiteral("● ") : QString{}) + tabTitle(page.name));
}

/// Follows who is there and what we may do.
void Chat::updatePages() {
    const auto& server = connection_.server();
    const bool online = connection_.state() == Connection::State::Online;
    const auto* self = connection_.self();

    const auto channel = self ? server.channels.find(self->channelId) : server.channels.end();
    const bool present = online && channel != server.channels.end();
    const auto update = [](const Page& page, bool enabled, const QString& hint) {
        page.input->setEnabled(enabled);
        page.input->setPlaceholderText(hint);
    };
    const bool mayWrite = present && connection_.can(permission::kWrite, self->channelId);
    update(pages_.front(), mayWrite,
           mayWrite  ? tr("Message to everyone in %1").arg(QString::fromStdString(channel->second.name))
           : present ? tr("You cannot write in this channel")
                     : QString{});

    for (auto& page : pages_) {
        if (&page == &pages_.front())
            continue;
        // After an interruption, numbers of sessions may belong to somebody else. Only an
        // account proves that it is the same person.
        if (!online || !server.users.contains(page.sessionId))
            page.sessionId = 0;
        if (online && !page.sessionId && page.accountId)
            for (const auto& [id, user] : server.users)
                if (user.accountId == page.accountId)
                    page.sessionId = id;
        const bool may = connection_.can(permission::kWrite);
        update(page, page.sessionId && may,
               !page.sessionId ? tr("%1 is not connected").arg(page.name)
               : !may          ? tr("You are not allowed to write messages")
                               : tr("Message to %1").arg(page.name));
    }
}

void Chat::send(QWidget* widget) {
    const auto page = std::find_if(pages_.begin(), pages_.end(),
                                   [widget](const Page& p) { return p.widget == widget; });
    const auto text = page->input->text().trimmed();
    if (text.isEmpty())
        return;
    if (page == pages_.begin())
        connection_.writeToChannel(text);
    else
        connection_.writeTo(page->sessionId, text);
    page->input->clear();
}

}  // namespace openspeak::app
