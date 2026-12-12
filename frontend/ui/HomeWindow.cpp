#include "ui/HomeWindow.h"

#include "ui/UiStyle.h"

#include <QtCore/QFile>
#include <QtCore/QIODevice>
#include <QtCore/QRectF>
#include <QtCore/QSize>
#include <QtGui/QIcon>
#include <QtGui/QPainter>
#include <QtGui/QPixmap>
#include <QtSvg/QSvgRenderer>
#include <QtWidgets/QFrame>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QSizePolicy>
#include <QtWidgets/QScrollArea>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QStyle>
#include <QtCore/QSet>
#include <QtCore/QTextBoundaryFinder>
#include <QtWidgets/QVBoxLayout>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace {


QByteArray svgData(const QString& path, const QString& color)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }

    QByteArray svg = file.readAll();
    if (!color.isEmpty()) {
        svg.replace("currentColor", color.toUtf8());
    }

    return svg;
}

QPixmap renderSvgResource(const QString& path, const QSize& size, const QString& color = QString())
{
    QSvgRenderer renderer(svgData(path, color));
    if (!renderer.isValid()) {
        return {};
    }

    QPixmap pixmap(size);
    pixmap.fill(Qt::transparent);

    QPainter painter(&pixmap);
    renderer.render(&painter, QRectF(QPointF(0, 0), QSizeF(size)));
    return pixmap;
}

QLabel* label(const QString& text, const char* objectName)
{
    auto* widget = new QLabel(text);
    widget->setObjectName(QString::fromUtf8(objectName));
    widget->setTextFormat(Qt::PlainText);
    widget->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    widget->setWordWrap(true);
    widget->setAttribute(Qt::WA_TransparentForMouseEvents);
    return widget;
}

QLabel* iconLabel(const char* iconName, int size, const QString& color = QStringLiteral("#eaf5f2"))
{
    auto* widget = new QLabel;
    widget->setFixedSize(size, size);
    widget->setAlignment(Qt::AlignCenter);
    widget->setAttribute(Qt::WA_TransparentForMouseEvents);
    const QString path = QStringLiteral(":/screenshare/ui/icons/%1.svg").arg(QString::fromUtf8(iconName));
    widget->setPixmap(renderSvgResource(path, QSize(size, size), color));
    return widget;
}

QPushButton* actionButton(const QString& text, const QString& objectName, const char* iconName)
{
    auto* button = new QPushButton(text);
    button->setObjectName(objectName);
    button->setCursor(Qt::PointingHandCursor);
    button->setMinimumHeight(42);
    if (!*iconName) return button;
    const QPixmap pixmap = renderSvgResource(
        QStringLiteral(":/screenshare/ui/icons/%1.svg").arg(QString::fromUtf8(iconName)),
        QSize(18, 18),
        QStringLiteral("#ffffff"));
    if (!pixmap.isNull()) {
        button->setIcon(QIcon(pixmap));
        button->setIconSize(QSize(18, 18));
    }
    return button;
}

// The artwork is part of the button, with one hit target and tab stop.
class HomeAction final : public QPushButton {
public:
    HomeAction(const QString& icon, bool primary)
        : icon_(svgData(QStringLiteral(":/screenshare/ui/icons/%1.svg").arg(icon), "#e3fff9")),
          primary_(primary) {}
protected:
    void paintEvent(QPaintEvent* event) override {
        QPushButton::paintEvent(event);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setClipRect(rect().adjusted(2,2,-2,-2));
        const bool small = width() < 395;
        p.translate(width() - (small ? 58 : 78), height()/2 + (isDown() ? 2 : 0));
        if (small) p.scale(.76,.76);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(165,255,225,9));
        for (int r : {102,84}) p.drawEllipse(QPoint(),r,r);
        p.setBrush(primary_ ? QColor("#1d4941") : QColor("#2b3734"));
        p.setPen(QColor(165,255,225,32));
        p.drawEllipse(QPoint(),67,67);
        p.rotate(primary_ ? -8 : 8);
        const QRectF card(-39,-33,78,66);
        p.setPen(primary_ ? QColor("#61a698") : QColor("#809891"));
        p.setBrush(primary_ ? QColor("#163d37") : QColor("#26322f"));
        p.drawRoundedRect(card.translated(primary_ ? 6 : -6,7),13,13);
        QLinearGradient gradient(card.topLeft(),card.bottomRight());
        gradient.setColorAt(0,primary_ ? "#57bbaa" : "#677b76");
        gradient.setColorAt(1,primary_ ? "#276f64" : "#374a47");
        p.setBrush(gradient);
        p.setPen(primary_ ? QColor("#8ee2d1") : QColor("#8eaaa3"));
        p.drawRoundedRect(card,13,13);
        icon_.render(&p, QRectF(-19,-19,38,38));
    }
private:
    QSvgRenderer icon_;
    bool primary_;
};

class RoomLabel final : public QLabel {
public:
    explicit RoomLabel(const char* name) {
        setObjectName(name);
        setTextFormat(Qt::PlainText);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    }
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setPen(palette().color(QPalette::WindowText));
        p.drawText(rect(), Qt::AlignVCenter | Qt::AlignLeft | Qt::TextSingleLine,
                   fontMetrics().elidedText(text(),Qt::ElideRight,width()));
    }
};
} // namespace

HomeWindow::HomeWindow(Actions actions, QWidget* parent)
    : QWidget(parent), actions_(std::move(actions))
{
    setObjectName("HomeWindow");
    setWindowTitle("ScreenShare");
    setWindowIcon(QIcon(QStringLiteral(":/screenshare/brand/screenshare-mark.svg")));
    setStyleSheet(uiStyleSheet());
    resize(820, 640);
    setMinimumSize(700, 500);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    root->addWidget(buildMainMenu(), 1);

}

RoomDirectoryWidget::RoomDirectoryWidget(std::function<void()> refresh, std::function<void(const QString&)> join, QWidget* parent)
    : QWidget(parent), request_(std::move(refresh)), join_(std::move(join)) {
    auto* layout = new QVBoxLayout(this); layout->setContentsMargins(0,0,0,0);
    layout->addWidget(buildRoomPanel());
    showRoomStatus("Connecting to room list…");
}

QWidget* HomeWindow::buildRoomPanel() {
    rooms_ = new RoomDirectoryWidget(actions_.requestRooms, actions_.openRoom, this);
    return rooms_;
}
void HomeWindow::refreshRooms() { rooms_->refreshRooms(); }
void HomeWindow::setPushedRooms(const QVector<HomeActiveRoom>& rooms, const QString& unavailable, bool shared) {
    rooms_->setPushedRooms(rooms, unavailable, shared);
    const auto title = shared ? "Create room" : "Start sharing";
    findChild<QLabel*>("HomeActionTitlePrimary")->setText(title);
    findChild<QLabel*>("HomeActionDetailPrimary")->setText(shared ? "Invite people to share" : "Share your screen");
    findChild<QPushButton*>("HomePrimary")->setAccessibleName(title);
}

QWidget* HomeWindow::buildMainMenu()
{
    auto* host = new QWidget;
    host->setObjectName("HomeContent");
    auto* layout = new QVBoxLayout(host);
    UiSpacing::applyPage(layout);

    auto* actions = new QHBoxLayout;
    actions->setContentsMargins(0, 0, 0, 0);
    actions->setSpacing(UiSpacing::SectionGap);
    actions->addWidget(buildActionPanel(
        "share",
        "Start Sharing",
        "Share your screen",
        "HomePrimary",
        actions_.createRoom));
    actions->addWidget(buildActionPanel(
        "link",
        "Join with invite",
        "Use a link or room ID",
        "HomeSecondary",
        actions_.joinRoom));
    layout->addLayout(actions);

    layout->addWidget(buildRoomPanel(), 1);
    return host;
}

QWidget* HomeWindow::buildActionPanel(
    const char* iconName,
    const QString& title,
    const QString& detail,
    const QString& buttonObjectName,
    std::function<void()> action)
{
    const bool primary = buttonObjectName == "HomePrimary";
    auto* button = new HomeAction(iconName,primary);
    button->setAccessibleName(title);
    button->setObjectName(buttonObjectName);
    button->setCursor(Qt::PointingHandCursor);
    button->setFixedHeight(150);
    button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto* text = new QVBoxLayout(button);
    text->setContentsMargins(22,0,98,0);
    text->setSpacing(5);
    text->addStretch();
    auto* heading = new QHBoxLayout;
    heading->setSpacing(5);
    auto* titleLabel = label(title, primary ? "HomeActionTitlePrimary" : "HomeActionTitle");
    titleLabel->setWordWrap(false);
    heading->addWidget(titleLabel);
    heading->addWidget(iconLabel("chevron-right",18));
    heading->addStretch();
    text->addLayout(heading);
    auto* subtitle = label(detail, primary ? "HomeActionDetailPrimary" : "HomeActionDetail");
    subtitle->setWordWrap(false);
    text->addWidget(subtitle);
    text->addStretch();

    QObject::connect(button, &QPushButton::clicked, button, [action = std::move(action)] {
        if (action) {
            action();
        }
    });
    return button;
}

QWidget* RoomDirectoryWidget::buildRoomPanel()
{
    auto* panel = new QFrame;
    panel->setObjectName("HomePanel");

    auto* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    auto* heading = new QHBoxLayout;
    heading->setContentsMargins(0, 0, 0, 0);
    heading->addWidget(label("Available rooms", "HomeSectionTitle"));
    roomCount_ = label("0", "HomeRoomCount");
    roomCount_->setAlignment(Qt::AlignCenter);
    roomCount_->setFixedHeight(22);
    heading->addWidget(roomCount_);
    heading->addStretch();
    search_ = new QLineEdit; search_->setObjectName("roomSearch"); search_->setPlaceholderText("Search rooms");
    search_->setAccessibleName("Search available rooms"); search_->setClearButtonEnabled(true);
    search_->setFixedWidth(220); search_->setFixedHeight(38);
    search_->addAction(QIcon(":/screenshare/ui/icons/search.svg"), QLineEdit::LeadingPosition);
    heading->addWidget(search_);
    connect(search_, &QLineEdit::textChanged, this, [this] { filterRooms(); });
    refreshRoomsButton_ = actionButton("", "HomeGhost", "refresh");
    refreshRoomsButton_->setFixedWidth(44);
    refreshRoomsButton_->setToolTip("Refresh rooms");
    refreshRoomsButton_->setAccessibleName("Refresh rooms");
    QObject::connect(refreshRoomsButton_, &QPushButton::clicked, this, [this] {
        refreshRooms();
    });
    heading->addWidget(refreshRoomsButton_);
    layout->addLayout(heading);
    directoryStatus_ = label("Connecting…", "HomeInfoSecondary");
    layout->addWidget(directoryStatus_);

    auto* listFrame = new QFrame; listFrame->setObjectName("HomeRoomList");
    auto* listLayout = new QVBoxLayout(listFrame); listLayout->setContentsMargins(0, 0, 0, 0); listLayout->setSpacing(0);
    listLayout->setContentsMargins(1,1,1,1);
    auto* roomList = new QWidget;
    roomListLayout_ = new QVBoxLayout(roomList);
    roomListLayout_->setContentsMargins(0, 0, 0, 0);
    roomListLayout_->setSpacing(0);
    emptyState_ = new QWidget;
    auto* emptyLayout = new QVBoxLayout(emptyState_);
    emptyLayout->addStretch();
    emptyLayout->addWidget(iconLabel("display",34,"#79cbbf"),0,Qt::AlignCenter);
    roomStatusLabel_ = label("Loading rooms...", "HomeEmptyState");
    roomStatusLabel_->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(roomStatusLabel_);
    emptyHint_ = label("Create a room or join with an invite.", "HomeInfoSecondary");
    emptyHint_->setAlignment(Qt::AlignCenter);
    emptyHint_->hide();
    emptyLayout->addWidget(emptyHint_);
    clearSearch_ = actionButton("Clear search", "HomeGhost", "");
    clearSearch_->setObjectName("clearRoomSearch"); clearSearch_->hide();
    emptyLayout->addWidget(clearSearch_, 0, Qt::AlignHCenter); emptyLayout->addStretch();
    connect(clearSearch_, &QPushButton::clicked, this, [this] { search_->clear(); search_->setFocus(); });
    roomListLayout_->addWidget(emptyState_, 1); roomListLayout_->addStretch();
    auto* scroll = new QScrollArea; scroll->setWidgetResizable(true); scroll->setFrameShape(QFrame::NoFrame);
    scroll->setObjectName("HomeRoomScroll");
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(roomList); listLayout->addWidget(scroll, 1); layout->addWidget(listFrame, 1);

    return panel;
}

QWidget* RoomDirectoryWidget::buildRoomRow(const HomeActiveRoom& room)
{
    auto* row = new QFrame;
    row->setObjectName("HomeRoomRow");
    row->setProperty("roomId", room.roomId);
    row->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    row->setFixedHeight(54);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(16, 3, 16, 3);
    layout->setSpacing(7);
    auto* avatar = label({}, "HomeRoomAvatar");
    avatar->setFixedSize(34,34);
    avatar->setAlignment(Qt::AlignCenter);
    avatar->setWordWrap(false);
    static const char* colors[] = {"#235449", "#463e5c", "#2b455b", "#524333", "#533a44"};
    avatar->setStyleSheet(QString("background:%1; border-radius:17px; font-weight:600;")
        .arg(colors[qHash(room.roomId,0) % std::size(colors)]));
    layout->addWidget(avatar);
    layout->addSpacing(5);
    auto* text = new QVBoxLayout;
    text->setSpacing(0);
    text->addWidget(new RoomLabel("HomeInfoPrimary"));
    text->addWidget(new RoomLabel("HomeHostNickname"));
    layout->addLayout(text, 1);
    layout->addWidget(iconLabel("viewers",19,"#b7c8c1"));
    auto* viewers = label({}, "HomeViewerCount");
    viewers->setFixedWidth(76);
    layout->addWidget(viewers);
    auto* accessIcon = iconLabel("globe",16,"#b7c8c1");
    accessIcon->setObjectName("HomeRoomAccessIcon");
    layout->addWidget(accessIcon);
    auto* status = label({}, "HomePublicStatus");
    status->setFixedWidth(88);
    layout->addWidget(status);
    auto* join = actionButton("Join", "HomeTinyButton", "");
    join->setFixedSize(78,34);
    join->setEnabled(room.joinable);
    QObject::connect(join, &QPushButton::clicked, this, [this, id = room.roomId] {
        if (join_) join_(id);
    });
    layout->addWidget(join, 0, Qt::AlignVCenter);
    return row;
}

void RoomDirectoryWidget::refreshRooms()
{
    if (request_) request_();
}

void RoomDirectoryWidget::setPushedRooms(const QVector<HomeActiveRoom>& rooms, const QString& unavailable, bool shared)
{
    shared_ = shared;
    directoryStatus_->setText(unavailable);
    directoryStatus_->setVisible(!unavailable.isEmpty());
    if (unavailable.isEmpty() || !rooms.empty()) updateRooms(rooms);
    else filterRooms();
    if (!unavailable.isEmpty()) for (auto* button : findChildren<QPushButton*>("HomeTinyButton")) {
        button->setEnabled(false); button->setText("Wait…"); button->setIcon({});
        button->setToolTip(unavailable); button->setAccessibleDescription(unavailable);
    }
    refreshRoomsButton_->setEnabled(true);
}

void RoomDirectoryWidget::updateRooms(const QVector<HomeActiveRoom>& rooms)
{
    if (roomListLayout_ == nullptr) {
        return;
    }

    QSet<QString> ids;
    for (const auto& room : rooms) ids.insert(room.roomId);
    // Keep existing row widgets and their order so pushes preserve focus/scroll.
    for (int i = roomListLayout_->count()-1; i >= 0; --i) {
        auto* item = roomListLayout_->itemAt(i); auto* widget = item->widget();
        if (widget && widget != emptyState_ && !ids.contains(widget->property("roomId").toString())) {
            delete roomListLayout_->takeAt(i); delete widget;
        }
    }
    for (const HomeActiveRoom& room : rooms) {
        QWidget* row = nullptr;
        for (int i = 0; i < roomListLayout_->count(); ++i) {
            auto* candidate = roomListLayout_->itemAt(i)->widget();
            if (candidate && candidate->property("roomId").toString() == room.roomId) { row = candidate; break; }
        }
        if (!row) { row = buildRoomRow(room); roomListLayout_->insertWidget(roomListLayout_->indexOf(emptyState_), row); }
        row->setProperty("searchName", room.name);
        row->setProperty("searchHost", room.hostNickname);
        auto* title = row->findChild<QLabel*>("HomeInfoPrimary");
        title->setText(room.name);
        title->setToolTip(room.name.toHtmlEscaped());
        auto* viewers = row->findChild<QLabel*>("HomeViewerCount");
        viewers->setText(room.viewerLimit > 0 ? QString("%1 / %2").arg(room.peerCount).arg(room.viewerLimit) : QString::number(room.peerCount));
        const auto capacity = room.viewerLimit > 0 ? QString("%1 of %2 viewer places occupied").arg(room.peerCount).arg(room.viewerLimit) :
            QString("%1 viewers").arg(room.peerCount);
        if (shared_) {
            viewers->setText(QString("%1 / %2").arg(room.peerCount+1).arg(room.viewerLimit+1));
            viewers->setToolTip(QString("%1 of %2 places occupied").arg(room.peerCount+1).arg(room.viewerLimit+1));
        } else viewers->setToolTip(capacity);
        viewers->setAccessibleName(viewers->toolTip());
        auto* host = row->findChild<QLabel*>("HomeHostNickname");
        host->setVisible(!room.hostNickname.isEmpty());
        host->setText("Hosted by " + room.hostNickname);
        host->setToolTip(room.hostNickname.toHtmlEscaped());
        const auto& name = room.hostNickname.isEmpty() ? room.name : room.hostNickname;
        QTextBoundaryFinder first(QTextBoundaryFinder::Grapheme, name);
        row->findChild<QLabel*>("HomeRoomAvatar")->setText(name.left(first.toNextBoundary()).toUpper());
        auto* join = row->findChild<QPushButton*>("HomeTinyButton");
        const bool full = room.availability == HomeActiveRoom::Availability::Full;
        const bool reconnecting = room.availability == HomeActiveRoom::Availability::Reconnecting;
        const bool available = room.joinable && !full && !reconnecting;
        join->setEnabled(available);
        join->setText(full ? "Full" : reconnecting || !room.joinable ? "Wait…" : "Join");
        const auto reason = full && shared_ ? QStringLiteral("The room is full.") : full ? QStringLiteral("This room is full. Wait for a viewer to leave or for the host to increase the limit.") :
            reconnecting ? QStringLiteral("The host is reconnecting. Joining will be available when the host returns.") :
            !room.joinable ? QStringLiteral("This room is temporarily unavailable.") : QStringLiteral("Join this room");
        join->setToolTip(reason); join->setAccessibleDescription(reason);
        join->setAccessibleName(QString("Join room %1").arg(room.name));
        auto* badge = row->findChild<QLabel*>("HomeLockedStatus");
        if (!badge) badge = row->findChild<QLabel*>("HomePublicStatus");
        badge->setText(room.passwordProtected ? "Password" : "Public");
        badge->setAccessibleName(room.passwordProtected ? "Password required" : "Public");
        const auto badgeName = room.passwordProtected ? "HomeLockedStatus" : "HomePublicStatus";
        if (badge->objectName() != badgeName) {
            badge->setObjectName(badgeName); badge->style()->unpolish(badge); badge->style()->polish(badge);
            row->findChild<QLabel*>("HomeRoomAccessIcon")->setPixmap(renderSvgResource(
                QString(":/screenshare/ui/icons/%1.svg").arg(room.passwordProtected ? "lock" : "globe"), QSize(16, 16),
                room.passwordProtected ? QStringLiteral("#e7c68a") : QStringLiteral("#b7c8c1")));
        }
    }

    filterRooms();
}

void RoomDirectoryWidget::filterRooms()
{
    const auto rows = findChildren<QFrame*>("HomeRoomRow");
    int matches = 0;
    const auto query = search_->text().trimmed();
    for (auto* row : rows) {
        const bool match = row->property("searchName").toString().contains(query, Qt::CaseInsensitive)
            || row->property("searchHost").toString().contains(query, Qt::CaseInsensitive);
        row->setVisible(match); matches += match;
    }
    roomCount_->setText(QString::number(matches));
    emptyHint_->setVisible(rows.empty() && directoryStatus_->text().isEmpty());
    directoryStatus_->setVisible(!rows.empty() && !directoryStatus_->text().isEmpty());
    roomStatusLabel_->setText(rows.empty() ?
        (directoryStatus_->text().isEmpty() ? QStringLiteral("No public rooms yet") : directoryStatus_->text()) :
        QStringLiteral("No matching rooms"));
    clearSearch_->setVisible(!rows.empty() && !matches);
    emptyState_->setVisible(!matches);
    roomListLayout_->setStretch(roomListLayout_->indexOf(emptyState_), matches ? 0 : 1);
    roomListLayout_->setStretch(roomListLayout_->count() - 1, matches ? 1 : 0);
}

void RoomDirectoryWidget::showRoomStatus(const QString& message)
{
    if (roomListLayout_ == nullptr) {
        return;
    }

    for (auto* row : findChildren<QFrame*>("HomeRoomRow")) delete row;
    roomStatusLabel_->setText(message); clearSearch_->hide(); emptyState_->show();
    roomListLayout_->setStretch(roomListLayout_->indexOf(emptyState_), 1);
    roomListLayout_->setStretch(roomListLayout_->count() - 1, 0);
}
