// SPDX-License-Identifier: GPL-3.0-only
#include "AuraShell.h"

#include <QAction>
#include <QButtonGroup>
#include <QCryptographicHash>
#include <QDateTime>
#include <QFontDatabase>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QImageReader>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QStyle>
#include <QStackedWidget>
#include <QTextDocumentFragment>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWindow>


#include "Application.h"
#include "AuraClient.h"
#include "AuraLinks.h"
#include "AuraModsPage.h"
#include "AuraServers.h"
#include "AuraServersPage.h"
#include "AuraSettingsPage.h"
#include "AuraSkinsPage.h"
#include "AuraStyle.h"
#include "AuraUpdater.h"
#include "AuraVersion.h"
#include "AuraWidgets.h"
#include "BuildConfig.h"
#include "DesktopServices.h"
#include "FileSystem.h"
#include "InstanceList.h"
#include "StringUtils.h"
#include "icons/IconList.h"
#include "minecraft/MinecraftInstance.h"
#include "minecraft/PackProfile.h"
#include "minecraft/auth/AccountList.h"
#include "minecraft/launch/MinecraftTarget.h"
#include "ui/InstanceWindow.h"
#include "ui/dialogs/CustomMessageBox.h"
#include "ui/dialogs/MSALoginDialog.h"
#include "ui/pages/BasePageProvider.h"
#include "ui/themes/AuraColors.h"
#include "net/NetJob.h"
#include "net/Request.h"
#include "ui/widgets/PageContainer.h"
#include "ui/widgets/ProjectDescriptionPage.h"

using Aura::createFrame;
using Aura::createLabel;
using Aura::createScrollArea;

namespace {
constexpr int s_resizeBorder = 8;
constexpr int s_sideWidth = 260;

QString loaderName(MinecraftInstance* instance)
{
    static const QList<std::pair<QString, QString>> s_loaders{
        { "net.fabricmc.fabric-loader", "Fabric" }, { "org.quiltmc.quilt-loader", "Quilt" },     { "net.neoforged", "NeoForge" },
        { "net.minecraftforge", "Forge" },          { "com.mumfrey.liteloader", "LiteLoader" },
    };
    for (const auto& [uid, name] : s_loaders) {
        if (!instance->getPackProfile()->getComponentVersion(uid).isEmpty()) {
            return name;
        }
    }
    return QStringLiteral("Vanilla");
}

/// The first picture in the text of some news
QUrl firstImage(const QString& html)
{
    static const QRegularExpression s_image("<img\\b[^>]*?\\bsrc\\s*=\\s*[\"']([^\"']+)[\"']", QRegularExpression::CaseInsensitiveOption);
    const QUrl url(s_image.match(html).captured(1).replace("&amp;", "&"));
    return url.scheme() == "https" || url.scheme() == QUrl(BuildConfig.NEWS_RSS_URL).scheme() ? url : QUrl();
}

void clearLayout(QLayout* layout)
{
    while (auto* item = layout->takeAt(0)) {
        if (auto* widget = item->widget()) {
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }
}

}  // namespace

AuraShell::AuraShell(Actions actions, QWidget* instanceView, QWidget* parent) : QWidget(parent), m_actions(std::move(actions))
{
    setObjectName("AuraShell");
    setAttribute(Qt::WA_StyledBackground);
    setMouseTracking(true);
    static const int s_fontId = QFontDatabase::addApplicationFont(":/aura/Nunito.ttf");
    const auto families = QFontDatabase::applicationFontFamilies(s_fontId);
    m_servers = new AuraServers(this);
    m_fontFamily = families.value(0, font().family());
    applyColors();
    connect(&AuraColors::instance(), &AuraColors::changed, this, &AuraShell::applyColors);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(36, 15, 36, 10);
    layout->setSpacing(15);

    m_topBar = createTopBar();
    layout->addWidget(m_topBar);

    m_stack = new QStackedWidget;
    m_playPage = createPlayPage();
    m_instancesPage = createInstancesPage(instanceView);
    m_embeddedPage = createEmbeddedPage();
    for (auto* page : { m_playPage, m_instancesPage, m_embeddedPage }) {
        m_stack->addWidget(page);
    }
    layout->addWidget(m_stack, 1);

    auto* footerHost = new QWidget;
    footerHost->setObjectName("auraFooterHost");
    m_footer = new QHBoxLayout(footerHost);
    m_footer->setContentsMargins(0, 0, 0, 0);
    m_footer->addStretch(1);
    m_footer->addWidget(createLabel(tr("%1 %2 is based on Prism Launcher and is not affiliated with it.")
                                        .arg(BuildConfig.LAUNCHER_DISPLAYNAME, QString::fromLatin1(Aura::VERSION)),
                                    "auraFooter"));
    m_footer->addStretch(1);
    layout->addWidget(footerHost);

    m_updater = new AuraUpdater(this);
    m_updateButton = new QPushButton;
    m_updateButton->setObjectName("auraUpdateButton");
    m_updateButton->setCursor(Qt::PointingHandCursor);
    m_updateButton->hide();
    m_footer->insertWidget(0, m_updateButton);
    connect(m_updateButton, &QPushButton::clicked, this, &AuraShell::showUpdate);
    connect(m_updater, &AuraUpdater::available, this, [this] {
        m_updateButton->setText(tr("Update to %1").arg(m_updater->version()));
        m_updateButton->show();
    });
    connect(m_updater, &AuraUpdater::restartNeeded, this, [this] { window()->close(); }, Qt::QueuedConnection);
    if (APPLICATION->settings()->get("EclipseClientEnabled").toBool()) {
        QTimer::singleShot(1500, this, &Aura::updateClientMods);
    }

    // Pages hold on to the instance, so they have to go before it does
    connect(APPLICATION->instances(), &QAbstractItemModel::rowsAboutToBeRemoved, this, &AuraShell::leaveInstancePages);

    connect(APPLICATION->accounts(), &AccountList::listChanged, this, &AuraShell::fillAccounts);
    connect(APPLICATION->accounts(), &AccountList::listActivityChanged, this, &AuraShell::fillAccounts);
    connect(APPLICATION->accounts(), &AccountList::defaultAccountChanged, this, &AuraShell::fillAccounts);

    // Many of these come at once
    auto* serversTimer = new QTimer(this);
    serversTimer->setSingleShot(true);
    serversTimer->setInterval(100);
    connect(serversTimer, &QTimer::timeout, this, &AuraShell::reloadServers);
    connect(m_servers, &QAbstractItemModel::modelReset, serversTimer, qOverload<>(&QTimer::start));
    connect(m_servers, &QAbstractItemModel::dataChanged, serversTimer, qOverload<>(&QTimer::start));
    reloadServers();

    updatePlayPage();
}

void AuraShell::applyColors()
{
    setPalette(AuraColors::palette());
    // The font is in the style sheet, because setting it does not reach into scroll areas
    setStyleSheet(QStringLiteral("QWidget { font-family: \"%1\"; }\n").arg(m_fontFamily) +
                  AuraColors::expand(QString::fromLatin1(Aura::STYLE_SHEET)));
}

QToolButton* AuraShell::createIconButton(const QString& icon, const QString& text, const char* objectName)
{
    auto* button = new QToolButton;
    button->setObjectName(objectName);
    button->setIcon(Aura::icon(icon, qstrcmp(objectName, "auraCloseButton") == 0    ? Aura::Role::Accent
                                      : qstrcmp(objectName, "auraBannerButton") == 0 ? Aura::Role::White
                                                                                     : Aura::Role::Text));
    button->setIconSize({ 22, 22 });
    button->setFixedSize(36, 36);
    button->setToolTip(text);
    button->setAccessibleName(text);
    button->setCursor(Qt::PointingHandCursor);
    return button;
}

QPushButton* AuraShell::createTab(Tab tab, const QString& icon, const QString& text)
{
    auto* button = new QPushButton(text);
    button->setIcon(Aura::icon(icon, Aura::Role::Faint, Aura::Role::Text));
    button->setIconSize({ 20, 20 });
    button->setCheckable(true);
    button->setCursor(Qt::PointingHandCursor);
    button->setFixedHeight(62);
    m_tabs->addButton(button, tab);
    return button;
}

QWidget* AuraShell::createTopBar()
{
    auto* bar = new QWidget;
    auto* layout = new QHBoxLayout(bar);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    auto* brand = new QHBoxLayout;
    brand->setSpacing(13);
    brand->addWidget(new AuraIconWidget(Aura::icon("logo"), 36));
    brand->addWidget(createLabel(BuildConfig.LAUNCHER_DISPLAYNAME, "auraTitle"));
    layout->addLayout(brand);
    layout->addStretch(1);

    auto* tabs = new QFrame;
    tabs->setObjectName("auraTabs");
    auto* tabsLayout = new QHBoxLayout(tabs);
    tabsLayout->setContentsMargins(0, 0, 0, 0);
    tabsLayout->setSpacing(0);
    m_tabs = new QButtonGroup(this);
    tabsLayout->addWidget(createTab(Play, "play", tr("Play")));
    tabsLayout->addWidget(createTab(Mods, "mods", tr("Mods")));
    tabsLayout->addWidget(createTab(Skins, "skins", tr("Skins")));
    tabsLayout->addWidget(createTab(Servers, "servers", tr("Servers")));
    m_tabs->button(Play)->setChecked(true);
    connect(m_tabs, &QButtonGroup::idClicked, this, [this](int id) { showTab(static_cast<Tab>(id)); });

    m_accountChip = new QPushButton;
    m_accountChip->setObjectName("auraAccount");
    m_accountChip->setCursor(Qt::PointingHandCursor);
    m_accountChip->setFixedHeight(62);
    auto* chipLayout = new QHBoxLayout(m_accountChip);
    chipLayout->setContentsMargins(12, 0, 12, 0);
    chipLayout->setSpacing(9);
    m_accountFace = new QLabel;
    m_accountFace->setFixedSize(38, 38);
    m_accountFace->setScaledContents(true);
    chipLayout->addWidget(m_accountFace);
    auto* chipText = new QVBoxLayout;
    chipText->setSpacing(0);
    chipText->addStretch();
    chipText->addWidget(createLabel(tr("Signed in as"), "auraAccountHint"));
    m_accountName = createLabel({}, "auraAccountName");
    chipText->addWidget(m_accountName);
    chipText->addStretch();
    chipLayout->addLayout(chipText);
    for (auto* label : m_accountChip->findChildren<QLabel*>()) {
        label->setAttribute(Qt::WA_TransparentForMouseEvents);
    }
    connect(m_accountChip, &QPushButton::clicked, this, &AuraShell::showAccounts);
    layout->addWidget(tabs);
    layout->addWidget(m_accountChip);
    layout->addSpacing(16);

    auto* buttons = new QHBoxLayout;
    buttons->setSpacing(9);

    m_accountButton = createIconButton("account", tr("Accounts"), "auraIconButton");
    connect(m_accountButton, &QToolButton::clicked, this, &AuraShell::showAccounts);
    buttons->addWidget(m_accountButton);

    m_settingsButton = createIconButton("settings", tr("Settings"), "auraIconButton");
    m_settingsButton->setCheckable(true);
    connect(m_settingsButton, &QToolButton::clicked, this, [this] { showTab(m_currentTab == Settings ? Play : Settings); });
    buttons->addWidget(m_settingsButton);

    auto* menu = createIconButton("menu", tr("Menu"), "auraIconButton");
    menu->setMenu(m_actions.mainMenu);
    menu->setPopupMode(QToolButton::InstantPopup);
    buttons->addWidget(menu);

    auto* maximize = createIconButton("maximize", tr("Maximize"), "auraIconButton");
    connect(maximize, &QToolButton::clicked, this, &AuraShell::toggleMaximized);
    buttons->addWidget(maximize);

    auto* minimize = createIconButton("minimize", tr("Minimize"), "auraIconButton");
    connect(minimize, &QToolButton::clicked, this, [this] { window()->showMinimized(); });
    buttons->addWidget(minimize);

    auto* close = createIconButton("close", tr("Close"), "auraCloseButton");
    connect(close, &QToolButton::clicked, this, [this] { window()->close(); });
    buttons->addWidget(close);
    layout->addLayout(buttons);

    return bar;
}

QWidget* AuraShell::createPlayPage()
{
    auto* page = new QWidget;
    auto* columns = new QHBoxLayout(page);
    columns->setContentsMargins(0, 0, 0, 0);
    columns->setSpacing(13);
    auto* layout = new QVBoxLayout;
    layout->setSpacing(12);
    columns->addLayout(layout, 1);

    // Banner
    auto* banner = new AuraBanner;
    banner->setMinimumHeight(170);
    auto* bannerLayout = new QGridLayout(banner);
    bannerLayout->setContentsMargins(22, 20, 22, 20);
    bannerLayout->setColumnStretch(0, 1);
    bannerLayout->setColumnStretch(2, 1);

    auto* center = new QVBoxLayout;
    center->setSpacing(4);
    center->addStretch();
    m_versionLabel = createLabel({}, "auraVersion");
    m_versionLabel->setAlignment(Qt::AlignCenter);
    center->addWidget(m_versionLabel);
    m_instanceLabel = createLabel({}, "auraInstance");
    m_instanceLabel->setAlignment(Qt::AlignCenter);
    center->addWidget(m_instanceLabel);
    center->addSpacing(14);
    m_changeButton = new QPushButton;
    m_changeButton->setObjectName("auraChange");
    m_changeButton->setFixedSize(216, 50);
    m_changeButton->setCursor(Qt::PointingHandCursor);
    connect(m_changeButton, &QPushButton::clicked, this, &AuraShell::showVersions);
    center->addWidget(m_changeButton, 0, Qt::AlignHCenter);
    center->addStretch();
    bannerLayout->addLayout(center, 0, 1);

    auto* bannerSide = new QVBoxLayout;
    bannerSide->setSpacing(11);
    bannerSide->addStretch();
    const auto addSide = [&](const QString& icon, const QString& text, auto callback) {
        auto* button = createIconButton(icon, text, "auraBannerButton");
        button->setFixedSize(40, 40);
        connect(button, &QToolButton::clicked, this, callback);
        bannerSide->addWidget(button);
        m_bannerButtons.append(button);
    };
    addSide("folder", tr("Open instance folder"), [this] { m_actions.instanceFolder->trigger(); });
    addSide("edit", tr("Edit instance"), [this] { m_actions.editInstance->trigger(); });
    addSide("console", tr("Open console"), [this] {
        if (m_instance) {
            APPLICATION->showInstanceWindow(m_instance, "console");
        }
    });
    bannerLayout->addLayout(bannerSide, 0, 2, Qt::AlignRight | Qt::AlignBottom);
    layout->addWidget(banner, 14);

    // Launch button
    m_launchButton = new QPushButton;
    m_launchButton->setObjectName("auraLaunch");
    m_launchButton->setFixedHeight(50);
    m_launchButton->setIconSize({ 26, 26 });
    m_launchButton->setCursor(Qt::PointingHandCursor);
    m_launchButton->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_launchButton, &QPushButton::clicked, this, &AuraShell::launchClicked);
    connect(m_launchButton, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        if (m_instance && m_actions.launch->menu() && !m_instance->isRunning()) {
            m_actions.launch->menu()->popup(m_launchButton->mapToGlobal(pos));
        }
    });
    layout->addWidget(m_launchButton);

    // News
    auto* newsCard = createFrame("auraCard");
    auto* newsCardLayout = new QVBoxLayout(newsCard);
    newsCardLayout->setContentsMargins(18, 12, 18, 12);
    auto* newsHeader = new QHBoxLayout;
    newsHeader->addWidget(createLabel(tr("LATEST NEWS"), "auraHeading"));
    newsHeader->addStretch();
    auto* moreNews = new QPushButton(tr("VIEW MORE"));
    moreNews->setObjectName("auraSmallButton");
    moreNews->setCursor(Qt::PointingHandCursor);
    connect(moreNews, &QPushButton::clicked, m_actions.moreNews, &QAction::trigger);
    newsHeader->addWidget(moreNews);
    newsCardLayout->addLayout(newsHeader);
    auto* newsContents = new QWidget;
    m_newsLayout = new QHBoxLayout(newsContents);
    m_newsLayout->setContentsMargins(0, 0, 0, 6);
    m_newsLayout->setSpacing(13);
    auto* newsArea = createScrollArea<AuraHorizontalScrollArea>(newsContents);
    newsArea->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    newsCardLayout->addWidget(newsArea, 1);
    layout->addWidget(newsCard, 10);

    // Servers

    auto* serverCard = createFrame("auraCard");
    auto* serverCardLayout = new QVBoxLayout(serverCard);
    serverCardLayout->setContentsMargins(16, 14, 12, 14);
    auto* serverHeader = new QHBoxLayout;
    serverHeader->addWidget(createLabel(tr("SERVERS"), "auraHeading"));
    serverHeader->addStretch();
    auto* moreServers = new QPushButton(tr("VIEW MORE"));
    moreServers->setObjectName("auraSmallButton");
    moreServers->setCursor(Qt::PointingHandCursor);
    connect(moreServers, &QPushButton::clicked, this, [this] { showTab(Servers); });
    serverHeader->addWidget(moreServers);
    serverCardLayout->addLayout(serverHeader);
    auto* serverContents = new QWidget;
    m_serversLayout = new QVBoxLayout(serverContents);
    m_serversLayout->setContentsMargins(0, 0, 6, 0);
    m_serversLayout->setSpacing(4);
    auto* serverArea = createScrollArea<QScrollArea>(serverContents);
    serverArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    serverCardLayout->addWidget(serverArea, 1);
    auto* side = createSide(serverCard);
    columns->addWidget(side);
    return page;
}

QWidget* AuraShell::createSide(QWidget* card)
{
    auto* side = new QWidget;
    side->setFixedWidth(s_sideWidth);
    auto* layout = new QVBoxLayout(side);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);
    layout->addWidget(card, 2);
    layout->addWidget(new AuraLogoCard, 1);
    return side;
}

QWidget* AuraShell::createLinks()
{
    auto* card = createFrame("auraCard");
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(4);

    QList<std::pair<QString, QString>> links;
    for (const auto& link : Aura::LINKS) {
        if (!link.second.isEmpty()) {
            links.append(link);
        }
    }
    auto title = tr("CONNECT WITH US");
    if (links.isEmpty()) {
        title = tr("PRISM LAUNCHER COMMUNITY");
        links = { { "Discord", BuildConfig.DISCORD_URL },
                  { "Matrix", BuildConfig.MATRIX_URL },
                  { "Reddit", BuildConfig.SUBREDDIT_URL },
                  { tr("Wiki"), BuildConfig.WIKI_URL } };
    }
    layout->addWidget(createLabel(title, "auraHeading"));
    layout->addSpacing(8);
    for (const auto& [name, url] : links) {
        if (url.isEmpty()) {
            continue;
        }
        auto* button = new QPushButton(name);
        button->setObjectName("auraAction");
        button->setIcon(Aura::icon("link"));
        button->setCursor(Qt::PointingHandCursor);
        button->setToolTip(url);
        button->setStyleSheet("text-align: left;");
        connect(button, &QPushButton::clicked, this, [target = QUrl(url)] { DesktopServices::openUrl(target); });
        layout->addWidget(button);
    }
    layout->addStretch();
    return card;
}

QWidget* AuraShell::createInstancesPage(QWidget* instanceView)
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);

    auto* header = new QHBoxLayout;
    auto* back = createIconButton("back", tr("Back"), "auraIconButton");
    connect(back, &QToolButton::clicked, this, [this] { showTab(Play); });
    header->addWidget(back);
    header->addWidget(createLabel(tr("CHOOSE AN INSTANCE"), "auraHeading"));
    header->addStretch();
    auto* add = new QPushButton(tr("New instance"));
    add->setObjectName("auraSmallButton");
    add->setIcon(Aura::icon("plus"));
    add->setFixedHeight(36);
    add->setCursor(Qt::PointingHandCursor);
    connect(add, &QPushButton::clicked, m_actions.addInstance, &QAction::trigger);
    header->addWidget(add);
    layout->addLayout(header);

    auto* body = new QHBoxLayout;
    body->setSpacing(15);
    auto* viewCard = createFrame("auraCard");
    auto* viewLayout = new QVBoxLayout(viewCard);
    viewLayout->setContentsMargins(10, 10, 10, 10);
    viewLayout->addWidget(instanceView);
    body->addWidget(viewCard, 1);

    auto* actionCard = createFrame("auraCard");
    actionCard->setFixedWidth(190);
    auto* actionLayout = new QVBoxLayout(actionCard);
    actionLayout->setContentsMargins(12, 12, 12, 12);
    actionLayout->setSpacing(6);
    for (auto* action : std::as_const(m_actions.instanceActions)) {
        auto* button = new QToolButton;
        button->setObjectName("auraAction");
        button->setDefaultAction(action);
        button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        button->setPopupMode(action->menu() && action != m_actions.launch ? QToolButton::InstantPopup : QToolButton::DelayedPopup);
        actionLayout->addWidget(button);
    }
    actionLayout->addStretch();
    body->addWidget(actionCard);
    layout->addLayout(body, 1);
    return page;
}

QWidget* AuraShell::createEmbeddedPage()
{
    auto* page = new QWidget;
    auto* columns = new QHBoxLayout(page);
    columns->setContentsMargins(0, 0, 0, 0);
    columns->setSpacing(13);
    auto* card = new QFrame;
    m_embeddedCard = card;
    columns->addWidget(card, 1);
    m_linksSide = createSide(createLinks());
    columns->addWidget(m_linksSide);
    m_embeddedLayout = new QVBoxLayout(card);
        m_embeddedEmpty = new QWidget;
    auto* emptyLayout = new QVBoxLayout(m_embeddedEmpty);
    emptyLayout->setSpacing(14);
    emptyLayout->addStretch();
    m_emptyLabel = createLabel({}, "auraMuted");
    m_emptyLabel->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(m_emptyLabel);
    m_emptyButton = new QPushButton;
    m_emptyButton->setObjectName("auraRedButton");
    m_emptyButton->setCursor(Qt::PointingHandCursor);
    connect(m_emptyButton, &QPushButton::clicked, this, [this] {
        if (m_currentTab == Skins) {
            m_actions.manageAccounts->trigger();
        } else {
            showVersions();
        }
    });
    emptyLayout->addWidget(m_emptyButton, 0, Qt::AlignHCenter);
    emptyLayout->addStretch();
    m_embeddedLayout->addWidget(m_embeddedEmpty);
    return page;
}

void AuraShell::setInstance(MinecraftInstance* instance)
{
    const bool changed = m_instance != instance;
    if (changed) {
        // Whatever page of the instance is open, it stays open for the new one
        const bool instancePage = m_currentTab == Mods;
        bool browsing = false;
        if (instancePage) {
            if (auto* mods = m_embedded ? m_embedded->findChild<AuraModsPage*>() : nullptr) {
                browsing = mods->isBrowsing();
            }
            closeEmbedded(false, true);
        }
        if (m_instance) {
            disconnect(m_instance, &BaseInstance::statusChanged, this, nullptr);
        }
        m_instance = instance;
        if (m_instance) {
            connect(m_instance, &BaseInstance::statusChanged, this, [this](BaseInstance::Status, BaseInstance::Status status) {
                if (status == BaseInstance::Status::Gone) {
                    leaveInstancePages();
                }
            });
        }
        if (instancePage) {
            openEmbedded(m_currentTab);
            if (auto* mods = browsing && m_embedded ? m_embedded->findChild<AuraModsPage*>() : nullptr) {
                mods->browse();
            }
        }
    }
    updatePlayPage();

    if (auto* servers = qobject_cast<AuraServersPage*>(m_embedded)) {
        servers->setCanJoin(!m_instance || !m_instance->isRunning());
    }
}

void AuraShell::updatePlayPage()
{
    const bool hasInstance = m_instance != nullptr;
    for (auto* button : std::as_const(m_bannerButtons)) {
        button->setEnabled(hasInstance);
    }

    if (!hasInstance) {
        const bool empty = APPLICATION->instances()->count() == 0;
        m_versionLabel->setText(empty ? tr("No instances yet") : tr("No instance selected"));
        m_instanceLabel->hide();
        m_changeButton->setText(tr("Choose Instance"));
        m_changeButton->setVisible(!empty);
        m_launchButton->setIcon(Aura::icon("plus", Aura::Role::OnAccent));
        m_launchButton->setText(empty ? tr("CREATE INSTANCE") : tr("CHOOSE INSTANCE"));
        m_launchButton->setToolTip({});
        m_launchButton->setEnabled(true);
        return;
    }

    const auto version = m_instance->getPackProfile()->getComponentVersion("net.minecraft");
    m_versionLabel->setText(version.isEmpty() ? m_instance->name() : tr("Minecraft %1").arg(version));
    m_instanceLabel->setText(m_instance->name());
    m_instanceLabel->setVisible(!version.isEmpty());
    m_changeButton->setText(tr("Change Version"));
    m_changeButton->show();

    if (m_instance->isRunning()) {
        m_launchButton->setIcon(Aura::icon("close", Aura::Role::OnAccent));
        m_launchButton->setText(tr("STOP"));
        m_launchButton->setToolTip(tr("Kill the running instance"));
        m_launchButton->setEnabled(true);
    } else {
        m_launchButton->setIcon(APPLICATION->icons()->getIcon(m_instance->iconKey()));
        m_launchButton->setText(tr("LAUNCH %1").arg(loaderName(m_instance).toUpper()));
        m_launchButton->setToolTip(tr("Right-click for more launch options"));
        m_launchButton->setEnabled(m_instance->canLaunch());
    }
}

void AuraShell::launchClicked()
{
    if (!m_instance) {
        if (APPLICATION->instances()->count() == 0) {
            m_actions.addInstance->trigger();
        } else {
            showVersions();
        }
        return;
    }
    (m_instance->isRunning() ? m_actions.kill : m_actions.launch)->trigger();
}

void AuraShell::joinServer(const QString& address)
{
    if (!m_instance) {
        showVersions();
    } else if (!m_instance->isRunning()) {
        APPLICATION->launch(m_instance, LaunchMode::Normal, std::make_shared<MinecraftTarget>(MinecraftTarget::parse(address, false)));
    }
}

void AuraShell::reloadServers()
{
    clearLayout(m_serversLayout);
    if (m_servers->rowCount() == 0) {
        auto* empty = createLabel(tr("No servers yet. Add them in the Servers tab."), "auraMuted");
        empty->setAlignment(Qt::AlignCenter);
        empty->setWordWrap(true);
        m_serversLayout->addWidget(empty, 1);
        return;
    }

    for (int i = 0; i < m_servers->rowCount(); i++) {
        const auto index = m_servers->index(i);
        const auto address = index.data(AuraServers::AddressRole).toString();
        const auto players = index.data(AuraServers::PlayersRole);
        const auto custom = index.data(AuraServers::CustomNameRole).toString();

        auto* row = new AuraRowButton;
        row->setObjectName("auraServer");
        row->setCursor(Qt::PointingHandCursor);
        row->setAccessibleName(index.data().toString());
        row->setToolTip(tr("Launch and join %1").arg(address));
        connect(row, &QPushButton::clicked, this, [this, address] { joinServer(address); });

        auto* rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(9, 7, 9, 7);
        rowLayout->setSpacing(9);
        const auto icon = index.data(Qt::DecorationRole).value<QIcon>();
        rowLayout->addWidget(new AuraIconWidget(icon.isNull() ? Aura::icon("servers", Aura::Role::Dim) : icon, 26));
        // There is not enough room for a whole message here, so only its text is shown, on as many lines as it takes
        auto* name = createLabel(custom.isEmpty() ? index.data().toString() : custom, custom.isEmpty() ? "auraServerMotd" : "auraServerName");
        name->setWordWrap(true);
        auto* dot = new QLabel;
        dot->setFixedSize(10, 10);
        const bool online = players.isValid() && players.toInt() >= 0;
        dot->setStyleSheet(QStringLiteral("background: %1; border-radius: 5px;")
                               .arg(QLatin1String(!players.isValid() ? "#55595e" : online ? "#1f7a27" : "#8a2225")));
        auto* count = createLabel(!players.isValid() ? QStringLiteral("…") : online ? QString::number(players.toInt()) : tr("Offline"),
                                  "auraServerCount");
        for (auto* label : { name, dot, count }) {
            label->setAttribute(Qt::WA_TransparentForMouseEvents);
        }
        rowLayout->addWidget(name, 1);
        rowLayout->addWidget(dot);
        rowLayout->addWidget(count);
        m_serversLayout->addWidget(row);
    }
    m_serversLayout->addStretch(1);
}

void AuraShell::setNews(const QList<NewsEntryPtr>& entries, const QString& message)
{
    clearLayout(m_newsLayout);
    if (entries.isEmpty()) {
        auto* label = createLabel(message, "auraMuted");
        label->setAlignment(Qt::AlignCenter);
        label->setWordWrap(true);
        m_newsLayout->addWidget(label, 1);
        return;
    }

    for (qsizetype i = 0; i < std::min<qsizetype>(entries.size(), 8); i++) {
        const auto& entry = entries.at(i);
        const auto excerpt = QTextDocumentFragment::fromHtml(entry->content).toPlainText().simplified().left(400);
        auto* card = new AuraNewsCard(entry->title, excerpt, i == 0);
        connect(card, &QPushButton::clicked, this, [this, entry] { showNews(entry); });
        m_newsLayout->addWidget(card);
        loadNewsImage(firstImage(entry->content), card);
    }
    m_newsLayout->addStretch(1);
}

void AuraShell::loadNewsImage(const QUrl& url, AuraNewsCard* card)
{
    if (!url.isValid()) {
        return;
    }
    const auto name = QString::fromLatin1(QCryptographicHash::hash(url.toEncoded(), QCryptographicHash::Sha1).toHex());
    auto entry = APPLICATION->metacache()->resolveEntry("feed", "images/" + name);
    NetJob::Ptr job{ new NetJob("News picture", APPLICATION->network()) };
    job->addNetAction(Net::Request::makeCached(url, entry));
    job->setAskRetry(false);
    const auto show = [card = QPointer(card), path = entry->getFullPath()] {
        if (!card) {
            return;
        }
        QImageReader reader(path);
        reader.setDecideFormatFromContent(true);
        // It only has to fill a card
        const auto size = reader.size();
        if (size.isValid() && size.width() > 900) {
            reader.setScaledSize(size.scaled(900, 900, Qt::KeepAspectRatioByExpanding));
        }
        if (const auto image = reader.read(); !image.isNull()) {
            card->setImage(image);
        }
    };
    connect(job.get(), &Task::succeeded, this, show);
    // Without a connection there may still be the one from last time
    connect(job.get(), &Task::failed, this, show);
    // The connection keeps the job until it is done
    connect(job.get(), &Task::finished, this, [job] {}, static_cast<Qt::ConnectionType>(Qt::QueuedConnection | Qt::SingleShotConnection));
    job->start();
}

void AuraShell::showNews(const NewsEntryPtr& entry)
{
    if (m_overlay) {
        return;
    }
    auto* overlay = showOverlay(entry->title, AuraOverlay::Placement::Center);
    const auto date = QDateTime::fromString(entry->updated, Qt::ISODate);
    overlay->setSubtitle(date.isValid() ? QLocale().toString(date.toLocalTime().date(), QLocale::LongFormat)
                                        : tr("News from %1").arg(BuildConfig.LAUNCHER_DISPLAYNAME));

    auto* text = new ProjectDescriptionPage;
    text->setObjectName("auraNewsText");
    text->setMetaEntry("feed");
    text->setFrameShape(QFrame::NoFrame);
    text->setOpenLinks(false);
    // Pictures get a line of their own
    static const QRegularExpression s_image("(<img\\b[^>]*>)", QRegularExpression::CaseInsensitiveOption);
    text->setHtml(StringUtils::htmlListPatch(QString(entry->content).replace(s_image, "</p><p>\\1</p><p>")));
    text->flush();
    const auto open = [](const QUrl& url) {
        if (url.scheme() == "https" || url.scheme() == "http") {
            DesktopServices::openUrl(url);
        }
    };
    connect(text, &QTextBrowser::anchorClicked, overlay, open);
    overlay->contents()->addWidget(text, 1);

    const QUrl link(entry->link.trimmed());
    if (link.scheme() == "https" || link.scheme() == "http") {
        auto* button = new QPushButton(tr("Open Link"));
        button->setObjectName("auraRedButton");
        button->setCursor(Qt::PointingHandCursor);
        button->setToolTip(link.toString());
        button->setFixedHeight(40);
        connect(button, &QPushButton::clicked, overlay, [open, link] { open(link); });
        overlay->contents()->addWidget(button);
    }
}

void AuraShell::setAccount(const QString& name, const QPixmap& face)
{
    if (m_currentTab == Skins && name != m_accountName->text()) {
        leaveEmbedded();
    }
    m_accountButton->setToolTip(name.isEmpty() ? tr("Accounts") : name);
    m_accountName->setText(name);
    m_accountChip->setAccessibleName(name);
    m_accountFace->setPixmap(face.isNull() ? Aura::icon("account", Aura::Role::Dim).pixmap(64, 64) : face);
    // A button does not take the size of the layout inside it
    for (auto* label : m_accountChip->findChildren<QLabel*>()) {
        label->ensurePolished();
    }
    m_accountChip->layout()->invalidate();
    m_accountChip->setFixedWidth(std::min(m_accountChip->layout()->sizeHint().width(), 190));
    m_accountChip->setVisible(!name.isEmpty());
}

AuraOverlay* AuraShell::showOverlay(const QString& title, AuraOverlay::Placement placement)
{
    auto* overlay = new AuraOverlay(title, placement, this);
    m_overlay = overlay;
    // The 3D skin preview is a window of its own, which would be on top of everything
    if (auto* skins = qobject_cast<AuraSkinsPage*>(m_embedded)) {
        skins->setPreviewVisible(false);
        connect(overlay, &AuraOverlay::dismissed, skins, [skins] { skins->setPreviewVisible(true); });
    }
    return overlay;
}

void AuraShell::showAccounts()
{
    if (m_overlay) {
        return;
    }
    auto* overlay = showOverlay(tr("SELECT ACCOUNT"), AuraOverlay::Placement::Right);

    auto* list = new QWidget;
    m_accountsLayout = new QVBoxLayout(list);
    m_accountsLayout->setContentsMargins(0, 0, 6, 0);
    m_accountsLayout->setSpacing(8);
    auto* area = createScrollArea<QScrollArea>(list);
    area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    overlay->contents()->addWidget(area, 1);
    fillAccounts();

    if (APPLICATION->capabilities() & Application::SupportsMSA) {
        auto* add = new QPushButton(tr("+ Microsoft Account"));
        add->setObjectName("auraGreenButton");
        add->setCursor(Qt::PointingHandCursor);
        connect(add, &QPushButton::clicked, this, [this] {
            auto account = MSALoginDialog::newAccount(window());
            if (account) {
                auto* accounts = APPLICATION->accounts();
                accounts->addAccount(account);
                if (accounts->count() == 1) {
                    accounts->setDefaultAccount(account);
                }
            }
        });
        overlay->contents()->addWidget(add);
    }
    auto* manage = new QPushButton(tr("More Options"));
    manage->setObjectName("auraSmallButton");
    manage->setCursor(Qt::PointingHandCursor);
    manage->setFixedHeight(40);
    connect(manage, &QPushButton::clicked, m_actions.manageAccounts, &QAction::trigger);
    overlay->contents()->addWidget(manage);
}

void AuraShell::fillAccounts()
{
    if (!m_accountsLayout) {
        return;
    }
    clearLayout(m_accountsLayout);

    auto* accounts = APPLICATION->accounts();
    const auto current = accounts->defaultAccount();
    for (int i = 0; i < accounts->count(); i++) {
        const auto account = accounts->at(i);
        auto* row = new QPushButton;
        row->setObjectName("auraAccountRow");
        row->setFixedHeight(76);
        row->setCheckable(true);
        row->setChecked(account == current);
        row->setCursor(Qt::PointingHandCursor);
        row->setAccessibleName(account->displayName());
        connect(row, &QPushButton::clicked, this, [row, account] {
            row->setChecked(true);
            if (APPLICATION->accounts()->defaultAccount() != account) {
                APPLICATION->accounts()->setDefaultAccount(account);
            }
        });

        auto* layout = new QHBoxLayout(row);
        layout->setContentsMargins(16, 0, 14, 0);
        layout->setSpacing(14);
        const auto face = account->getFace();
        layout->addWidget(new AuraIconWidget(face.isNull() ? Aura::icon("account", Aura::Role::Dim) : QIcon(face), 48));
        auto* text = new QVBoxLayout;
        text->setSpacing(0);
        text->addStretch();
        text->addWidget(createLabel(account == current ? tr("Currently using") : tr("Click to use"),
                                    account == current ? "auraRowCurrent" : "auraRowHint"));
        text->addWidget(createLabel(account->displayName(), "auraRowName"));
        text->addStretch();
        layout->addLayout(text, 1);
        for (auto* label : row->findChildren<QLabel*>()) {
            label->setAttribute(Qt::WA_TransparentForMouseEvents);
        }

        auto* remove = createIconButton("trash", tr("Remove account"), "auraCloseButton");
        // It cannot be removed while the game or a refresh is using it
        remove->setEnabled(!account->isActive() && !account->isInUse());
        connect(remove, &QToolButton::clicked, this, [this, account] {
            const auto response =
                CustomMessageBox::selectable(window(), tr("Remove account?"), tr("Do you really want to delete this account?"),
                                             QMessageBox::Question, QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
                    ->exec();
            if (response != QMessageBox::Yes) {
                return;
            }
            auto* list = APPLICATION->accounts();
            for (int row = 0; row < list->count(); row++) {
                if (list->at(row) == account) {
                    list->removeAccount(list->index(row));
                    break;
                }
            }
        });
        layout->addWidget(remove);
        m_accountsLayout->addWidget(row);
    }
    if (accounts->count() == 0) {
        auto* empty = createLabel(tr("Add a Microsoft account to play."), "auraMuted");
        empty->setAlignment(Qt::AlignCenter);
        m_accountsLayout->addWidget(empty);
    }
    m_accountsLayout->addStretch(1);
}

void AuraShell::showVersions()
{
    if (m_overlay) {
        return;
    }
    auto* overlay = showOverlay(tr("SELECT A VERSION"), AuraOverlay::Placement::Center);

    auto* contents = new QWidget;
    auto* host = new QVBoxLayout(contents);
    host->setContentsMargins(0, 0, 8, 0);
    auto* grid = new QGridLayout;
    grid->setSpacing(16);
    host->addLayout(grid);
    host->addStretch();

    constexpr int columns = 4;
    int cards = 0;
    const auto addCard = [&](const QString& title, const QString& subtitle) {
        auto* card = new QPushButton;
        card->setObjectName("auraVersionCard");
        card->setFixedHeight(104);
        card->setMinimumWidth(120);
        card->setCursor(Qt::PointingHandCursor);
        card->setAccessibleName(subtitle.isEmpty() ? title : subtitle);
        card->setToolTip(subtitle);
        auto* layout = new QVBoxLayout(card);
        layout->addStretch();
        for (auto* label : { createLabel(title, "auraVersionName"), createLabel(subtitle, "auraHint") }) {
            label->setAlignment(Qt::AlignCenter);
            label->setAttribute(Qt::WA_TransparentForMouseEvents);
            // Long names are cut off instead of making the column wider
            label->setMinimumWidth(1);
            label->setVisible(!label->text().isEmpty());
            layout->addWidget(label);
        }
        layout->addStretch();
        grid->addWidget(card, cards / columns, cards % columns);
        cards++;
        return card;
    };

    auto* instances = APPLICATION->instances();
    for (int i = 0; i < instances->count(); i++) {
        auto* instance = instances->at(i);
        auto* profile = instance->getPackProfile();
        auto version = profile->getComponentVersion("net.minecraft");
        if (version.isEmpty()) {
            if (auto result = profile->reload(Net::Mode::Offline); !result) {
                qWarning() << "Failed to reload components:" << result.error();
            }
            version = profile->getComponentVersion("net.minecraft");
        }
        const auto loader = loaderName(instance).toLower();
        const auto title = version.isEmpty()     ? instance->name()
                           : loader == "vanilla" ? version
                                                 : QStringLiteral("%1-%2").arg(version, loader);
        auto* card = addCard(title, version.isEmpty() ? QString() : instance->name());
        card->setCheckable(true);
        card->setChecked(instance == m_instance);
        connect(card, &QPushButton::clicked, this, [this, overlay, id = instance->id()] {
            overlay->dismiss();
            if (m_instance && m_instance->id() == id) {
                return;
            }
            // Something on the page may have to be saved first
            auto* pages = qobject_cast<PageContainer*>(m_embedded);
            if (!pages || pages->saveAll()) {
                emit instanceChosen(id);
            }
        });
    }
    if (!Aura::clientPack().isEmpty() && !Aura::clientInstance()) {
        auto* client = addCard(tr("ECLIPSE Client"), tr("Install for Minecraft %1").arg(Aura::clientGameVersion()));
        connect(client, &QPushButton::clicked, this, [this, overlay] {
            overlay->dismiss();
            emit clientRequested();
        });
    }
    auto* add = addCard(tr("+ New"), tr("Create an instance"));
    connect(add, &QPushButton::clicked, this, [this, overlay] {
        overlay->dismiss();
        m_actions.addInstance->trigger();
    });
    auto* manage = addCard(tr("Manage"), tr("Edit, copy, export or delete"));
    connect(manage, &QPushButton::clicked, this, [this, overlay] {
        overlay->dismiss();
        showInstances();
    });
    for (int column = 0; column < columns; column++) {
        grid->setColumnStretch(column, 1);
    }

    auto* area = createScrollArea<QScrollArea>(contents);
    area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    overlay->contents()->addWidget(area);
}

void AuraShell::showUpdate()
{
    if (m_overlay || m_updater->version().isEmpty()) {
        return;
    }
    auto* overlay = showOverlay(tr("UPDATE TO %1").arg(m_updater->version()), AuraOverlay::Placement::Center);

    auto* notes = createLabel(m_updater->notes().isEmpty() ? tr("There is a new version of the launcher.") : m_updater->notes(), "auraMuted");
    notes->setWordWrap(true);
    notes->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    auto* area = createScrollArea<QScrollArea>(notes);
    area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    overlay->contents()->addWidget(area, 1);

    auto* status = createLabel({}, "auraStrong");
    status->setWordWrap(true);
    overlay->contents()->addWidget(status);
    auto* bar = new QProgressBar;
    bar->hide();
    overlay->contents()->addWidget(bar);

    auto* button = new QPushButton(m_updater->canInstall() ? tr("Download and Restart") : tr("Open the Download Page"));
    button->setObjectName("auraRedButton");
    button->setCursor(Qt::PointingHandCursor);
    button->setFixedHeight(40);
    button->setEnabled(!m_updater->isBusy());
    overlay->contents()->addWidget(button);

    connect(button, &QPushButton::clicked, overlay, [this, button, status, bar] {
        if (!m_updater->canInstall()) {
            DesktopServices::openUrl(m_updater->page());
            return;
        }
        // It would lose track of the game
        if (!m_servers->canEdit()) {
            status->setText(tr("Close the game first."));
            return;
        }
        button->setEnabled(false);
        status->setText(tr("Downloading..."));
        bar->show();
        m_updater->install();
    });
    connect(m_updater, &AuraUpdater::progress, bar, [bar](qint64 received, qint64 total) {
        bar->setMaximum(total > 0 ? 1000 : 0);
        bar->setValue(total > 0 ? static_cast<int>(received * 1000 / total) : 0);
    });
    connect(m_updater, &AuraUpdater::failed, overlay, [button, status, bar](const QString& reason) {
        bar->hide();
        status->setText(reason);
        button->setEnabled(true);
    });
}

void AuraShell::addFooterWidget(QWidget* widget)
{
    m_footer->addWidget(widget);
}

void AuraShell::markTab(Tab tab)
{
    // No tab is checked while the settings are open
    m_tabs->setExclusive(false);
    for (auto* button : m_tabs->buttons()) {
        button->setChecked(m_tabs->id(button) == tab);
    }
    m_tabs->setExclusive(true);
    m_settingsButton->setChecked(tab == Settings);
}

void AuraShell::showTab(Tab tab)
{
    if (tab != Play) {
        openEmbedded(tab);
        return;
    }
    if (!closeEmbedded()) {
        markTab(m_currentTab);
        return;
    }
    m_stack->setCurrentWidget(m_playPage);
    m_currentTab = Play;
    markTab(Play);
}

void AuraShell::showInstances()
{
    showTab(Play);
    if (m_currentTab == Play) {
        m_stack->setCurrentWidget(m_instancesPage);
    }
}

void AuraShell::openEmbedded(Tab tab)
{
    if (m_embedded && tab == m_currentTab) {
        return;
    }
    if (!closeEmbedded()) {
        markTab(m_currentTab);
        return;
    }

    // Two editors for the same files would overwrite each other's changes
    if (tab == Mods && m_instance && m_instance->window()) {
        showTab(Play);
        APPLICATION->showInstanceWindow(m_instance, "mods");
        return;
    }

    m_currentTab = tab;
    markTab(tab);
    m_linksSide->setVisible(tab == Mods);
    // The others consist of cards themselves
    const bool plain = tab != Mods;
    m_embeddedCard->setObjectName(plain ? "auraPlain" : "auraCard");
    m_embeddedCard->style()->unpolish(m_embeddedCard);
    m_embeddedCard->style()->polish(m_embeddedCard);
    m_embeddedLayout->setContentsMargins(plain ? QMargins() : QMargins(16, 12, 16, 14));
    m_stack->setCurrentWidget(m_embeddedPage);

    if (tab == Settings) {
        m_embedded = new AuraSettingsPage(m_actions.settings, m_actions.repair, m_actions.licenses, m_embeddedPage);
    } else if (tab == Servers) {
        auto* page = new AuraServersPage(m_servers, m_embeddedPage);
        page->setCanJoin(!m_instance || !m_instance->isRunning());
        connect(page, &AuraServersPage::joinRequested, this, &AuraShell::joinServer);
        m_embedded = page;
    } else if (tab == Skins) {
        if (m_actions.skins->isEnabled()) {
            m_embedded = new AuraSkinsPage(m_embeddedPage, APPLICATION->accounts()->defaultAccount());
        }
        m_emptyLabel->setText(tr("Skins need a Microsoft account. Sign in to one, and close the game if it is running."));
        m_emptyButton->setText(tr("Manage Accounts"));
    } else {
        if (m_instance) {
            m_embedded = createModsPage();
        }
        m_emptyLabel->setText(tr("Create or choose an instance first."));
        m_emptyButton->setText(tr("Choose Instance"));
    }

    m_embeddedEmpty->setVisible(m_embedded == nullptr);
    if (m_embedded) {
        m_embeddedLayout->addWidget(m_embedded, 1);
        m_embedded->show();
    }
}

PageContainer* AuraShell::createModsPage()
{
    GenericPageProvider provider(m_instance->name());
    provider.addPageCreator([this]() -> BasePage* {
        const auto version = m_instance->getPackProfile()->getComponentVersion("net.minecraft");
        auto* page = new AuraModsPage(m_instance, m_instance->loaderModList(), QStringLiteral("%1 %2").arg(version, loaderName(m_instance)));
        connect(page, &AuraModsPage::instancesRequested, this, &AuraShell::showVersions, Qt::QueuedConnection);
        connect(page, &AuraModsPage::browsingChanged, m_linksSide, [this](bool browsing) { m_linksSide->setVisible(!browsing); });
        return page;
    });
    auto* container = new PageContainer(&provider, "mods", m_embeddedPage);
    container->hidePageList();
    container->hideHeader();
    return container;
}

bool AuraShell::closeEmbedded(bool immediately, bool force)
{
    if (!m_embedded) {
        return true;
    }
    if (auto* pages = qobject_cast<PageContainer*>(m_embedded); pages && !pages->prepareToClose() && !force) {
        return false;
    }
    if (auto* settings = qobject_cast<AuraSettingsPage*>(m_embedded); settings && !settings->saveAndClose() && !force) {
        return false;
    }
    if (immediately) {
        delete m_embedded;
    } else {
        m_embedded->hide();
        m_embedded->deleteLater();
        m_embedded = nullptr;
    }
    return true;
}

void AuraShell::leaveEmbedded()
{
    if (m_currentTab != Play) {
        showTab(Play);
    }
}

void AuraShell::leaveInstancePages()
{
    if (m_currentTab == Mods) {
        showTab(Play);
    }
}

void AuraShell::toggleMaximized()
{
    if (window()->isMaximized()) {
        window()->showNormal();
    } else {
        window()->showMaximized();
    }
}

// The window has no system frame, so moving and resizing is handled here

Qt::Edges AuraShell::edgesAt(const QPoint& pos) const
{
    Qt::Edges edges;
    if (window()->isMaximized() || window()->isFullScreen()) {
        return edges;
    }
    if (pos.x() < s_resizeBorder) {
        edges |= Qt::LeftEdge;
    } else if (pos.x() >= width() - s_resizeBorder) {
        edges |= Qt::RightEdge;
    }
    if (pos.y() < s_resizeBorder) {
        edges |= Qt::TopEdge;
    } else if (pos.y() >= height() - s_resizeBorder) {
        edges |= Qt::BottomEdge;
    }
    return edges;
}

void AuraShell::mousePressEvent(QMouseEvent* event)
{
    auto* handle = window()->windowHandle();
    if (event->button() != Qt::LeftButton || !handle) {
        QWidget::mousePressEvent(event);
        return;
    }
    const auto pos = event->position().toPoint();
    if (const auto edges = edgesAt(pos)) {
        handle->startSystemResize(edges);
    } else if (pos.y() <= m_topBar->geometry().bottom()) {
        handle->startSystemMove();
    }
}

void AuraShell::mouseMoveEvent(QMouseEvent* event)
{
    const auto edges = edgesAt(event->position().toPoint());
    if (edges == (Qt::LeftEdge | Qt::TopEdge) || edges == (Qt::RightEdge | Qt::BottomEdge)) {
        setCursor(Qt::SizeFDiagCursor);
    } else if (edges == (Qt::RightEdge | Qt::TopEdge) || edges == (Qt::LeftEdge | Qt::BottomEdge)) {
        setCursor(Qt::SizeBDiagCursor);
    } else if (edges & (Qt::LeftEdge | Qt::RightEdge)) {
        setCursor(Qt::SizeHorCursor);
    } else if (edges & (Qt::TopEdge | Qt::BottomEdge)) {
        setCursor(Qt::SizeVerCursor);
    } else {
        unsetCursor();
    }
    QWidget::mouseMoveEvent(event);
}

void AuraShell::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && event->position().y() <= m_topBar->geometry().bottom()) {
        toggleMaximized();
    }
}

void AuraShell::leaveEvent(QEvent* event)
{
    unsetCursor();
    QWidget::leaveEvent(event);
}
