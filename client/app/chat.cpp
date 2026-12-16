#include "app/chat.hpp"

#include <QApplication>
#include <QDesktopServices>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMimeData>
#include <QProgressBar>
#include <QPushButton>
#include <QStandardPaths>
#include <QToolButton>
#include <QRegularExpression>
#include <QTabBar>
#include <QTabWidget>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextCursor>
#include <QTextDocument>
#include <QTime>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace openspeak::app {
namespace {

constexpr int kMaxLength = 2000;  // Of the server.
constexpr int kMaxLines = 1000;
/// Links in the log that save an offered file.
const QString kOfferScheme = QStringLiteral("openspeak-file");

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

QString sizeText(std::uint64_t bytes) {
    return QLocale{}.formattedDataSize(static_cast<qint64>(bytes));
}

/// Like 0:42 or 1:05:30.
QString durationText(double seconds) {
    const auto total = static_cast<qint64>(std::ceil(std::max(0.0, seconds)));
    const auto hours = total / 3600, minutes = total / 60 % 60, rest = total % 60;
    return hours > 0 ? QStringLiteral("%1:%2:%3").arg(hours).arg(minutes, 2, 10, QChar{u'0'}).arg(rest, 2, 10, QChar{u'0'})
                     : QStringLiteral("%1:%2").arg(minutes).arg(rest, 2, 10, QChar{u'0'});
}

}  // namespace

QString safeFileName(const QString& name) {
    QString safe;
    for (const auto c : name)
        safe += c.category() == QChar::Other_Control || QStringLiteral("<>:\"/\\|?*").contains(c) ? u'_' : c;
    // Windows drops dots and spaces at the end, and some names are devices.
    while (safe.endsWith(u'.') || safe.endsWith(u' '))
        safe.chop(1);
    safe = safe.trimmed();
    static const QRegularExpression device{QStringLiteral(R"(^(con|prn|aux|nul|com\d|lpt\d)(\..*)?$)"),
                                           QRegularExpression::CaseInsensitiveOption};
    if (device.match(safe).hasMatch())
        safe.prepend(u'_');
    return safe.isEmpty() || safe.startsWith(u'.') ? QStringLiteral("file") + safe : safe;
}

Chat::Chat(Connection& connection, QWidget* parent)
    : QWidget{parent}, connection_{connection}, tabs_{new QTabWidget} {
    tabs_->setObjectName("conversations");
    tabs_->setDocumentMode(true);
    tabs_->setTabsClosable(true);
    tabs_->setElideMode(Qt::ElideRight);
    transfers_ = new QWidget;
    transfers_->setObjectName("transfers");
    auto* transfersLayout = new QVBoxLayout{transfers_};
    transfersLayout->setContentsMargins(0, 4, 0, 0);
    rowsLayout_ = new QVBoxLayout;
    rowsLayout_->setSpacing(2);
    transfersLayout->addLayout(rowsLayout_);
    clearTransfers_ = new QPushButton{tr("Remove finished")};
    clearTransfers_->setObjectName("clearTransfers");
    transfersLayout->addWidget(clearTransfers_, 0, Qt::AlignRight);
    connect(clearTransfers_, &QPushButton::clicked, &connection_, &Connection::clearTransfers);

    auto* layout = new QVBoxLayout{this};
    layout->setContentsMargins({});
    layout->addWidget(tabs_, 1);
    layout->addWidget(transfers_);
    setAcceptDrops(true);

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
    connect(&connection_, &Connection::fileOffered, this, &Chat::showOffer);
    connect(&connection_, &Connection::transfersChanged, this, &Chat::updateTransfers);
    connect(&connection_, &Connection::stateChanged, this, &Chat::updatePages);
    connect(&connection_, &Connection::serverChanged, this, &Chat::updatePages);
    updatePages();
    updateTransfers();
}

void Chat::changeEvent(QEvent* event) {
    // Links keep the color they were written with, which may be unreadable on the new background.
    if (event->type() == QEvent::PaletteChange) {
        QTextCharFormat color;
        color.setForeground(palette().link());
        for (const auto& page : pages_) {
            std::vector<std::pair<int, int>> links;
            for (auto block = page.view->document()->begin(); block.isValid(); block = block.next())
                for (auto it = block.begin(); !it.atEnd(); ++it)
                    if (const auto text = it.fragment(); text.charFormat().isAnchor())
                        links.emplace_back(text.position(), text.position() + text.length());
            QTextCursor cursor{page.view->document()};
            for (const auto& [start, end] : links) {
                cursor.setPosition(start);
                cursor.setPosition(end, QTextCursor::KeepAnchor);
                cursor.mergeCharFormat(color);
            }
        }
    }
    QWidget::changeEvent(event);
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
    connect(page.view, &QTextBrowser::anchorClicked, this, [this](const QUrl& url) {
        if (url.scheme() == QStringLiteral("https") || url.scheme() == QStringLiteral("http"))
            QDesktopServices::openUrl(url);
        else if (url.scheme() == kOfferScheme)
            save(url.path().toUInt());
    });
    page.input = new QLineEdit;
    page.input->setMaxLength(kMaxLength);
    page.input->setAccessibleName(tr("Message"));
    connect(page.input, &QLineEdit::returnPressed, this,
            [this, widget = page.widget] { send(widget); });
    page.file = new QToolButton;
    page.file->setText(tr("File…"));
    page.file->setToolTip(tr("Send a file. You can also drop files and folders here."));
    connect(page.file, &QToolButton::clicked, this, &Chat::chooseFiles);
    page.folder = new QToolButton;
    page.folder->setText(tr("Folder…"));
    page.folder->setToolTip(tr("Send a folder with everything in it."));
    connect(page.folder, &QToolButton::clicked, this, &Chat::chooseFolder);

    auto* layout = new QVBoxLayout{page.widget};
    layout->setContentsMargins(0, 4, 0, 0);
    layout->setSpacing(4);
    layout->addWidget(page.view, 1);
    auto* inputRow = new QHBoxLayout;
    inputRow->addWidget(page.input, 1);
    inputRow->addWidget(page.file);
    inputRow->addWidget(page.folder);
    layout->addLayout(inputRow);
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
    if (message.from == 0 && !message.botName.empty()) {
        // A bot that is not connected, through the HTTP API. There is nobody to answer.
        const auto name = tr("%1 (bot)").arg(QString::fromStdString(message.botName));
        add(pages_.front(), QStringLiteral("<b>%1:</b> %2")
                                .arg((message.to ? tr("%1 to you").arg(name) : name).toHtmlEscaped(),
                                     messageHtml(QString::fromStdString(message.text))));
        if (pages_.front().widget != tabs_->currentWidget())
            setUnread(pages_.front().widget, true);
        return;
    }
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
    const auto name = QString::fromStdString(author->second.nickname);
    add(*page, QStringLiteral("<b>%1:</b> %2")
                   .arg((author->second.bot ? tr("%1 (bot)").arg(name) : name).toHtmlEscaped(),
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
    const bool files = online && connection_.filesSupported();
    for (auto* button : {pages_.front().file, pages_.front().folder}) {
        button->setVisible(files);
        button->setEnabled(present && connection_.maySendFiles(self->channelId));
    }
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
        for (auto* button : {page.file, page.folder}) {
            button->setVisible(files);
            button->setEnabled(page.sessionId && connection_.maySendFiles(std::nullopt));
        }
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

Chat::Page* Chat::currentPage() {
    const auto page = std::find_if(pages_.begin(), pages_.end(),
                                   [this](const Page& p) { return p.widget == tabs_->currentWidget(); });
    return page == pages_.end() ? nullptr : &*page;
}

bool Chat::mayDropFiles() const {
    const auto* self = connection_.self();
    const auto* current = tabs_->currentWidget();
    if (!self || connection_.state() != Connection::State::Online)
        return false;
    if (current == pages_.front().widget)
        return connection_.maySendFiles(self->channelId);
    const auto page = std::find_if(pages_.begin(), pages_.end(), [current](const Page& p) { return p.widget == current; });
    return page != pages_.end() && page->sessionId && connection_.maySendFiles(std::nullopt);
}

void Chat::sendFiles(const QStringList& paths) {
    auto* page = currentPage();
    if (!page || !mayDropFiles())
        return;
    const auto to = page == &pages_.front() ? std::nullopt : std::optional{page->sessionId};
    for (const auto& path : paths)
        if (!connection_.offerFile(path, to))
            add(*page, QStringLiteral("<i>%1</i>")
                           .arg(escaped(tr("%1 cannot be sent: it is empty or cannot be read")
                                            .arg(QFileInfo{path}.fileName()))));
}

void Chat::chooseFiles() {
    const auto paths = QFileDialog::getOpenFileNames(this, tr("Send files"));
    if (!paths.isEmpty())
        sendFiles(paths);
}

void Chat::chooseFolder() {
    const auto path = QFileDialog::getExistingDirectory(this, tr("Send a folder"));
    if (!path.isEmpty())
        sendFiles({path});
}

void Chat::dragEnterEvent(QDragEnterEvent* event) {
    const auto urls = event->mimeData()->urls();
    if (!urls.isEmpty() && std::all_of(urls.begin(), urls.end(), [](const QUrl& u) { return u.isLocalFile(); }) &&
        mayDropFiles())
        event->acceptProposedAction();
}

void Chat::dropEvent(QDropEvent* event) {
    QStringList paths;
    for (const auto& url : event->mimeData()->urls())
        if (url.isLocalFile())
            paths << url.toLocalFile();
    sendFiles(paths);
    event->acceptProposedAction();
}

void Chat::showOffer(const FileOffer& offer) {
    const auto& users = connection_.server().users;
    const auto author = users.find(offer.from);
    if (author == users.end())
        return;
    const bool own = offer.from == connection_.server().ownSessionId;
    auto* page = &pages_.front();
    if (offer.to) {
        const auto other = own ? users.find(*offer.to) : author;
        if (other == users.end())
            return;
        page = &pageFor(other->second);
    }
    const auto file = QStringLiteral("%1 (%2)").arg(QString::fromStdString(offer.name), sizeText(offer.size));
    if (own) {
        const auto text = offer.folder ? tr("You offer the folder %1") : tr("You offer %1");
        add(*page, QStringLiteral("<i>%1</i>").arg(escaped(text.arg(file))));
        return;
    }
    const auto text = offer.folder ? tr("offers the folder %1") : tr("offers %1");
    add(*page, QStringLiteral("<b>%1</b> %2 <a href=\"%3:%4\">%5</a>")
                   .arg(QString::fromStdString(author->second.nickname).toHtmlEscaped(),
                        escaped(text.arg(file)), kOfferScheme)
                   .arg(offer.offerId)
                   .arg(tr("Save…")));
    if (page->widget != tabs_->currentWidget())
        setUnread(page->widget, true);
    if (offer.to)
        QApplication::alert(window());
}

void Chat::save(std::uint32_t offerId) {
    const auto* offer = connection_.offer(offerId);
    if (!offer) {
        addEvent(tr("This file is not offered any more."));
        return;
    }
    const QDir downloads{QStandardPaths::writableLocation(QStandardPaths::DownloadLocation)};
    const auto name = safeFileName(QString::fromStdString(offer->name));
    if (offer->folder) {
        // Into the folder chosen, under its own name, which nothing there has yet.
        const auto where = QFileDialog::getExistingDirectory(this, tr("Save the folder %1 in").arg(name),
                                                             downloads.absolutePath());
        if (where.isEmpty())
            return;
        const QDir parent{where};
        auto path = parent.filePath(name);
        for (int n = 2; QFileInfo::exists(path) || QFileInfo::exists(path + QStringLiteral(".part")); ++n)
            path = parent.filePath(QStringLiteral("%1 (%2)").arg(name).arg(n));
        connection_.acceptFile(offerId, path);
        return;
    }
    const auto path = QFileDialog::getSaveFileName(this, tr("Save file"), downloads.filePath(name));
    if (!path.isEmpty())
        connection_.acceptFile(offerId, path);
}

void Chat::updateTransfers() {
    const auto& transfers = connection_.transfers();
    // Rows of transfers that are gone, which are always those that are over.
    for (auto it = rows_.begin(); it != rows_.end();) {
        if (std::none_of(transfers.begin(), transfers.end(), [&](const Transfer& t) { return t.id == it->id; })) {
            it->widget->deleteLater();
            it = rows_.erase(it);
        } else {
            ++it;
        }
    }
    bool finished = false;
    for (const auto& transfer : transfers) {
        auto row = std::find_if(rows_.begin(), rows_.end(), [&](const Row& r) { return r.id == transfer.id; });
        if (row == rows_.end()) {
            Row created{transfer.id, new QWidget, new QLabel, new QProgressBar, new QPushButton};
            auto* layout = new QHBoxLayout{created.widget};
            layout->setContentsMargins({});
            layout->addWidget(created.label, 1);
            created.progress->setMaximumWidth(120);
            created.progress->setTextVisible(false);
            layout->addWidget(created.progress);
            layout->addWidget(created.button);
            rowsLayout_->addWidget(created.widget);
            connect(created.button, &QPushButton::clicked, this, [this, id = transfer.id] {
                for (const auto& t : connection_.transfers()) {
                    if (t.id != id)
                        continue;
                    if (t.status == Transfer::Status::Done)
                        QDesktopServices::openUrl(
                            QUrl::fromLocalFile(t.folder ? t.path : QFileInfo{t.path}.absolutePath()));
                    else
                        connection_.cancelTransfer(id);
                }
            });
            rows_.push_back(created);
            row = std::prev(rows_.end());
        }
        const auto name = transfer.sending ? tr("%1 to %2", "a file, a person") : tr("%1 from %2", "a file, a person");
        QString status;
        switch (transfer.status) {
        case Transfer::Status::Waiting:
            status = tr("waiting until others are done");
            break;
        case Transfer::Status::Connecting:
            status = tr("connecting…");
            break;
        case Transfer::Status::Running:
            status = transfer.relayed ? tr("through the server, encrypted") : tr("directly");
            if (transfer.bytesPerSecond > 0)
                status += QStringLiteral(" · %1/s").arg(sizeText(static_cast<std::uint64_t>(transfer.bytesPerSecond)));
            if (const auto left = transfer.secondsLeft())
                status += QStringLiteral(" · ") + tr("%1 left").arg(durationText(*left));
            break;
        case Transfer::Status::Done:
            status = transfer.sending ? tr("sent") : tr("saved");
            break;
        case Transfer::Status::Failed:
            status = tr("failed");
            break;
        case Transfer::Status::Cancelled:
            status = tr("cancelled");
            break;
        }
        const bool running = transfer.status == Transfer::Status::Waiting ||
                             transfer.status == Transfer::Status::Connecting || transfer.status == Transfer::Status::Running;
        finished = finished || !running;
        row->label->setText(name.arg(transfer.name, transfer.peerName) + QStringLiteral(" – ") + status);
        row->label->setToolTip(transfer.error.isEmpty() ? transfer.path : transfer.error);
        row->progress->setRange(0, 1000);
        row->progress->setValue(transfer.size ? static_cast<int>(transfer.bytes * 1000 / transfer.size) : 0);
        row->progress->setVisible(running);
        row->button->setText(running ? tr("Cancel") : tr("Show"));
        row->button->setVisible(running || (transfer.status == Transfer::Status::Done && !transfer.sending));
    }
    transfers_->setVisible(!transfers.empty());
    clearTransfers_->setVisible(finished);
}

}  // namespace openspeak::app
