// SPDX-License-Identifier: GPL-3.0-only
#include "AuraSettingsPage.h"

#include <QAction>
#include <QButtonGroup>
#include <QComboBox>
#include <QDir>
#include <QEvent>
#include <QFrame>
#include <QGridLayout>
#include <QIntValidator>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSlider>
#include <QStyle>
#include <QStyleOptionFrame>
#include <QFileDialog>
#include <QVBoxLayout>
#include <utility>

#include "Application.h"
#include "AuraWidgets.h"
#include "HardwareInfo.h"
#include "settings/SettingsObject.h"
#include "translations/TranslationsModel.h"
#include "minecraft/launch/SandboxLaunch.h"
#include "ui/pages/BasePage.h"
#include "ui/pages/BasePageProvider.h"
#include "ui/themes/AuraTheme.h"
#include "ui/themes/ThemeManager.h"
#include "ui/widgets/PageContainer.h"

namespace {
/// The chip of the sandbox cards; not a page of the regular settings
const QString s_sandboxPage = "aura-sandbox";

/// Wheel scrolls the page, and does not change values by accident
template <typename Control>
class NoWheel : public Control {
   public:
    using Control::Control;

   protected:
    void wheelEvent(QWheelEvent* event) override { event->ignore(); }
};

/// Starts another line when there is no more room
class FlowLayout : public QLayout {
   public:
    FlowLayout(int horizontalSpacing, int verticalSpacing) : m_horizontalSpacing(horizontalSpacing), m_verticalSpacing(verticalSpacing)
    {
        setContentsMargins(0, 0, 0, 0);
    }
    ~FlowLayout() override { qDeleteAll(m_items); }

    void addItem(QLayoutItem* item) override { m_items.append(item); }
    int count() const override { return static_cast<int>(m_items.size()); }
    QLayoutItem* itemAt(int index) const override { return m_items.value(index); }
    QLayoutItem* takeAt(int index) override { return index >= 0 && index < m_items.size() ? m_items.takeAt(index) : nullptr; }

    Qt::Orientations expandingDirections() const override { return {}; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override { return arrange({ 0, 0, width, 0 }, false); }

    void setGeometry(const QRect& rect) override
    {
        QLayout::setGeometry(rect);
        arrange(rect, true);
    }

    QSize sizeHint() const override
    {
        QSize size(0, 0);
        for (const auto* item : m_items) {
            const auto hint = item->sizeHint();
            size = { size.width() + hint.width() + (size.width() > 0 ? m_horizontalSpacing : 0), std::max(size.height(), hint.height()) };
        }
        return size;
    }

    QSize minimumSize() const override
    {
        QSize size(0, 0);
        for (const auto* item : m_items) {
            size = size.expandedTo(item->minimumSize());
        }
        return size;
    }

   private:
    int arrange(const QRect& rect, bool apply) const
    {
        int x = 0;
        int y = 0;
        int lineHeight = 0;
        for (auto* item : m_items) {
            const auto hint = item->sizeHint();
            const int width = std::min(hint.width(), rect.width());
            if (x > 0 && x + width > rect.width()) {
                x = 0;
                y += lineHeight + m_verticalSpacing;
                lineHeight = 0;
            }
            if (apply) {
                const QRect place(rect.x() + x, rect.y() + y, width, hint.height());
                item->setGeometry(QStyle::visualRect(parentWidget()->layoutDirection(), rect, place));
            }
            x += width + m_horizontalSpacing;
            lineHeight = std::max(lineHeight, hint.height());
        }
        return y + lineHeight;
    }

    QList<QLayoutItem*> m_items;
    int m_horizontalSpacing;
    int m_verticalSpacing;
};

/// Keeps its height-for-width to itself. With it, box layouts take the preferred height as the minimum, up to the whole window.
class FlowRow : public QWidget {
   public:
    FlowRow() { setLayout(new FlowLayout(6, 6)); }
    bool hasHeightForWidth() const override { return false; }

   protected:
    bool event(QEvent* event) override
    {
        const bool result = QWidget::event(event);
        if (event->type() == QEvent::Resize || event->type() == QEvent::LayoutRequest || event->type() == QEvent::Show) {
            setFixedHeight(layout()->heightForWidth(width()));
        }
        return result;
    }
};

/// The hint is next to the title, or below it when they do not fit
class CardHeader : public QWidget {
   public:
    CardHeader(const QString& title, const QString& hint)
        : m_title(Aura::createLabel(title, "auraStrong")), m_hint(Aura::createLabel(hint, "auraHint"))
    {
        for (auto* label : { m_title, m_hint }) {
            label->setParent(this);
            label->setWordWrap(true);
        }
        QSizePolicy policy(QSizePolicy::Preferred, QSizePolicy::Preferred);
        policy.setHeightForWidth(true);
        setSizePolicy(policy);
    }

    QSize sizeHint() const override { return { lineWidth(m_title) + SPACING + lineWidth(m_hint), lineHeight() }; }
    QSize minimumSizeHint() const override
    {
        return { std::max(m_title->minimumSizeHint().width(), m_hint->minimumSizeHint().width()), lineHeight() };
    }
    int heightForWidth(int width) const override
    {
        if (fits(width)) {
            return lineHeight();
        }
        return m_title->heightForWidth(width) + LINE_SPACING + m_hint->heightForWidth(width);
    }

   protected:
    bool event(QEvent* event) override
    {
        if (event->type() == QEvent::LayoutRequest) {
            updateGeometry();
            arrange();
        }
        return QWidget::event(event);
    }
    void resizeEvent(QResizeEvent* /*event*/) override { arrange(); }

   private:
    static constexpr int SPACING = 12;
    static constexpr int LINE_SPACING = 2;

    static int lineWidth(QLabel* label)
    {
        label->ensurePolished();
        // With some reserve, so that rounding does not wrap it
        return label->fontMetrics().horizontalAdvance(label->text()) + 4;
    }
    int lineHeight() const
    {
        m_title->ensurePolished();
        m_hint->ensurePolished();
        return std::max(m_title->fontMetrics().height(), m_hint->fontMetrics().height());
    }
    bool fits(int width) const { return sizeHint().width() <= width; }

    void arrange()
    {
        QRect title = rect();
        QRect hint = rect();
        if (fits(width())) {
            title.setWidth(lineWidth(m_title));
            hint.setLeft(width() - lineWidth(m_hint));
        } else {
            title.setHeight(m_title->heightForWidth(width()));
            hint.setTop(title.bottom() + 1 + LINE_SPACING);
        }
        m_title->setGeometry(QStyle::visualRect(layoutDirection(), rect(), title));
        m_hint->setGeometry(QStyle::visualRect(layoutDirection(), rect(), hint));
    }

    QLabel* m_title;
    QLabel* m_hint;
};

/// Read-only, shows both ends of a path that is too long
class PathLine : public QLineEdit {
   public:
    explicit PathLine(QString path) : m_path(std::move(path))
    {
        setObjectName("auraLine");
        setReadOnly(true);
        setToolTip(m_path);
    }

   protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QLineEdit::resizeEvent(event);
        elide();
    }
    void changeEvent(QEvent* event) override
    {
        QLineEdit::changeEvent(event);
        if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange) {
            elide();
        }
    }

   private:
    void elide()
    {
        QStyleOptionFrame option;
        initStyleOption(&option);
        // QLineEdit has 2 pixels on both sides of the text, and the cursor is one
        const int width = style()->subElementRect(QStyle::SE_LineEditContents, &option, this).width() - 5;
        setText(fontMetrics().elidedText(m_path, Qt::ElideMiddle, width));
        setCursorPosition(0);
    }

    QString m_path;
};

/// Not all of the regular pages scroll by themselves
class ScrollPage : public QScrollArea, public BasePage {
   public:
    explicit ScrollPage(BasePage* page) : m_page(page)
    {
        auto* contents = dynamic_cast<QWidget*>(page);
        setObjectName("auraScroll");
        setFrameShape(QFrame::NoFrame);
        // Some do, and would get a second scroll bar next to their own
        m_scrollsItself = contents->findChild<QScrollArea*>() != nullptr;
        setWidgetResizable(!m_scrollsItself);
        if (m_scrollsItself) {
            setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
            setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        }
        setWidget(contents);
        // Scroll areas turn this on for what is in them, and it would cover the background of the window
        contents->setAutoFillBackground(false);
        for (auto* area : contents->findChildren<QScrollArea*>()) {
            if (area->widget()) {
                area->widget()->setAutoFillBackground(false);
            }
        }
    }

    QString id() const override { return m_page->id(); }
    QString displayName() const override { return m_page->displayName(); }
    QIcon icon() const override { return m_page->icon(); }
    bool apply() override { return m_page->apply(); }
    bool shouldDisplay() const override { return m_page->shouldDisplay(); }
    QString helpPage() const override { return m_page->helpPage(); }
    void openedImpl() override { m_page->opened(); }
    void closedImpl() override { m_page->closed(); }
    void setParentContainer(BasePageContainer* container) override
    {
        BasePage::setParentContainer(container);
        m_page->setParentContainer(container);
    }
    void retranslate() override { m_page->retranslate(); }

   protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QScrollArea::resizeEvent(event);
        if (m_scrollsItself) {
            widget()->resize(viewport()->size());
        }
    }

   private:
    BasePage* m_page;
    bool m_scrollsItself = false;
};

class ScrollPageProvider : public BasePageProvider {
   public:
    explicit ScrollPageProvider(BasePageProvider* provider) : m_provider(provider) {}
    virtual ~ScrollPageProvider() = default;

    QList<BasePage*> getPages() override
    {
        QList<BasePage*> pages;
        for (auto* page : m_provider->getPages()) {
            pages.append(new ScrollPage(page));
        }
        return pages;
    }
    QString dialogTitle() override { return m_provider->dialogTitle(); }

   private:
    BasePageProvider* m_provider;
};

using PageNames = QList<std::pair<QString, QString>>;

PageNames pageNames(const QList<BasePage*>& pages)
{
    PageNames names;
    for (const auto* page : pages) {
        if (page->shouldDisplay()) {
            names.append({ page->id(), page->displayName() });
        }
    }
    return names;
}

/// Only the pages themselves know how they are called, and creating all of them takes a while
PageNames pageNames(bool refresh)
{
    static PageNames s_names;
    static QString s_language;
    const auto language = APPLICATION->translations()->selectedLanguage();
    if (auto* provider = APPLICATION->globalSettingsProvider(); provider && (refresh || s_names.isEmpty() || s_language != language)) {
        const auto pages = provider->getPages();
        s_names = pageNames(pages);
        s_language = language;
        qDeleteAll(pages);
    }
    return s_names;
}

QPushButton* createButton(const QString& text)
{
    auto* button = new QPushButton(text);
    button->setObjectName("auraRedButton");
    button->setCursor(Qt::PointingHandCursor);
    return button;
}

QComboBox* createCombo()
{
    auto* combo = new NoWheel<QComboBox>;
    combo->setObjectName("auraCombo");
    combo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    combo->setMinimumWidth(210);
    combo->setCursor(Qt::PointingHandCursor);
    return combo;
}

/// The text is always a number in the range once editing is finished
QLineEdit* createNumber(int minimum, int maximum, int value)
{
    auto* number = new QLineEdit(QString::number(value));
    number->setObjectName("auraNumber");
    number->setValidator(new QIntValidator(0, 999999, number));
    number->setAlignment(Qt::AlignCenter);
    number->setFixedSize(70, 30);
    QObject::connect(number, &QLineEdit::editingFinished, number, [number, minimum, maximum] {
        number->setText(QString::number(std::clamp(number->text().toInt(), minimum, maximum)));
    });
    return number;
}
}  // namespace

AuraSettingsPage::AuraSettingsPage([[maybe_unused]] QAction* allSettings, QAction* repair, QAction* licenses, QWidget* parent)
    : QWidget(parent), m_repair(repair), m_licenses(licenses)
{
    m_layout = new QVBoxLayout(this);
    m_layout->setContentsMargins(0, 0, 0, 0);
    m_layout->setSpacing(10);
    m_title = Aura::createLabel({}, "auraPageTitle");
    m_layout->addWidget(m_title);

    auto* row = new QHBoxLayout;
    row->setSpacing(12);
    m_chipRow = new FlowRow;
    row->addWidget(m_chipRow, 1, Qt::AlignTop);
    m_saveButton = createButton({});
    // The chips stay where they are
    auto policy = m_saveButton->sizePolicy();
    policy.setRetainSizeWhenHidden(true);
    m_saveButton->setSizePolicy(policy);
    m_saveButton->hide();
    connect(m_saveButton, &QPushButton::clicked, this, [this] { save(false); });
    row->addWidget(m_saveButton, 0, Qt::AlignTop);
    m_layout->addLayout(row);

    createChips();
    retranslate();

    // The settings window can still be opened from other places, and it reads and writes the same settings
    connect(APPLICATION, &Application::globalSettingsAboutToOpen, this, [this] {
        if (!m_saving) {
            showPage({});
            if (auto* focused = focusWidget()) {
                focused->clearFocus();
            }
        }
    });
    connect(APPLICATION, &Application::globalSettingsApplied, this, [this] {
        if (!m_saving) {
            rebuildEssentials();
        }
    });
}

void AuraSettingsPage::createChips()
{
    m_chips = new QButtonGroup(this);
    m_chips->setExclusive(true);
    const auto add = [this](const QString& id) {
        auto* chip = new QPushButton;
        chip->setObjectName("auraChoice");
        chip->setCheckable(true);
        chip->setCursor(Qt::PointingHandCursor);
        m_chips->addButton(chip, static_cast<int>(m_pageIds.size()));
        m_chipRow->layout()->addWidget(chip);
        m_pageIds.append(id);
    };
    add({});
    add(s_sandboxPage);
    for (const auto& [id, name] : pageNames(false)) {
        add(id);
    }
    checkChip({});
    connect(m_chips, &QButtonGroup::idClicked, this, [this](int index) { showPage(m_pageIds.at(index)); });
}

void AuraSettingsPage::checkChip(const QString& id)
{
    if (auto* chip = m_chips->button(static_cast<int>(m_pageIds.indexOf(id)))) {
        chip->setChecked(true);
    }
}

void AuraSettingsPage::showPage(const QString& id)
{
    if (!m_pageIds.contains(id)) {
        return;
    }
    if (id.isEmpty() || id == s_sandboxPage) {
        if (!m_container || save(true)) {
            const bool changed = m_cardsPage != id || !m_essentials;
            m_cardsPage = id;
            if (changed) {
                removeEssentials();
                createEssentials();
            }
        }
    } else if (m_container) {
        m_container->selectPage(id);
    } else {
        createContainer(id);
    }
    // Pages can refuse to be left
    checkChip(m_container ? m_container->selectedPage()->id() : m_cardsPage);
    m_saveButton->setVisible(m_container != nullptr);
}

void AuraSettingsPage::createContainer(const QString& id)
{
    // Line edits save when they lose the focus, and the pages have to see that
    if (auto* focused = focusWidget(); focused && m_essentials && m_essentials->isAncestorOf(focused)) {
        focused->clearFocus();
    }
    removeEssentials();

    ScrollPageProvider provider(APPLICATION->globalSettingsProvider());
    m_container = new PageContainer(&provider, id, this);
    m_container->hidePageList();
    m_container->hideHeader();
    m_layout->addWidget(m_container, 1);
    m_container->show();
}

bool AuraSettingsPage::saveAndClose()
{
    // While saving, this is the owner reacting to globalSettingsApplied
    return !m_saving && (!m_container || save(true));
}

bool AuraSettingsPage::save(bool close)
{
    // Pages can show messages while saving
    if (!m_container || m_saving) {
        return false;
    }
    const QScopedValueRollback saving(m_saving, true);

    // Instance windows save before and load after. This is not modal, so that can not be done when opening the pages.
    emit APPLICATION->globalSettingsAboutToOpen();
    {
        const SettingsObject::Lock lock(APPLICATION->settings());
        if (!(close ? m_container->prepareToClose() : m_container->saveAll())) {
            return false;
        }
    }
    if (close) {
        m_container->hide();
        m_container->deleteLater();
        m_container = nullptr;
    }
    emit APPLICATION->globalSettingsApplied();
    return true;
}

void AuraSettingsPage::changeEvent(QEvent* event)
{
    QWidget::changeEvent(event);
    // There are several of these events for one change, and it can come from a widget that is replaced here
    if (event->type() == QEvent::LanguageChange && !m_retranslating) {
        m_retranslating = true;
        QMetaObject::invokeMethod(
            this,
            [this] {
                m_retranslating = false;
                retranslate();
            },
            Qt::QueuedConnection);
    }
}

void AuraSettingsPage::retranslate()
{
    m_title->setText(tr("SETTINGS"));
    m_saveButton->setText(tr("Save"));
    m_chips->button(0)->setText(tr("Essentials"));
    m_chips->button(1)->setText(tr("Sandbox"));
    for (const auto& [id, name] : m_container ? pageNames(m_container->getPages()) : pageNames(m_essentials != nullptr)) {
        if (auto* chip = m_chips->button(static_cast<int>(m_pageIds.indexOf(id)))) {
            chip->setText(name);
        }
    }
    if (m_container) {
        return;
    }
    if (m_essentials) {
        rebuildEssentials();
    } else {
        createEssentials();
    }
}

void AuraSettingsPage::rebuildEssentials()
{
    if (!m_essentials) {
        return;
    }
    const int position = m_essentials->verticalScrollBar()->value();
    removeEssentials();
    createEssentials();
    // The range is known once it has been laid out
    QMetaObject::invokeMethod(
        m_essentials.data(), [area = m_essentials.data(), position] { area->verticalScrollBar()->setValue(position); },
        Qt::QueuedConnection);
}

void AuraSettingsPage::removeEssentials()
{
    if (m_essentials) {
        m_essentials->hide();
        m_layout->removeWidget(m_essentials);
        m_essentials->deleteLater();
        m_essentials = nullptr;
    }
}

void AuraSettingsPage::createEssentials()
{
    auto* contents = new QWidget;
    auto* host = new QVBoxLayout(contents);
    host->setContentsMargins(0, 0, 8, 0);
    m_grid = new QGridLayout;
    m_grid->setSpacing(10);
    m_grid->setColumnStretch(0, 1);
    m_grid->setColumnStretch(1, 1);
    m_cards = 0;
    host->addLayout(m_grid);
    host->addStretch();
    m_essentials = Aura::createScrollArea<QScrollArea>(contents);
    m_layout->addWidget(m_essentials, 1);

    if (m_cardsPage == s_sandboxPage) {
        addSandbox();
        return;
    }
    addMemory();
    addInstanceFolder();
    addJvmArgs();
    addResolution();
    addTheme();
    addLanguage();
    addChoice(tr("Graphics Performance"), tr("Which graphics card runs the game"), "UseDiscreteGpu", tr("High Performance"),
              tr("System Default"));
    addChoice(tr("Window"), tr("How the game window opens"), "LaunchMaximized", tr("Maximized"), tr("Resolution above"));
    addLogViewer();
    addChoice(tr("Close Launcher"), tr("Hide the launcher while the game runs"), "CloseAfterLaunch", tr("On"), tr("Off"));
    addChoice(tr("Mod Dependencies"), tr("Offer required mods when downloading one"), "ModDependenciesDisabled", tr("On"), tr("Off"), true);
    addChoice(tr("Updates"), tr("Look for new versions of the launcher"), "AuraCheckUpdates", tr("On"), tr("Off"));
    addChoice(tr("Discord"), tr("Show what you are playing on your Discord profile"), "DiscordRichPresence", tr("On"), tr("Off"));
    addButton(tr("Repair Game"), tr("Clears cached metadata, to download it again"), tr("Repair"), m_repair);
    addButton(tr("Third Party Licenses"), tr("Third-party code and components"), tr("Third Party Licenses"), m_licenses);
    addChoice(tr("Eclipse Client"), tr("Load the Eclipse standalone client when the game starts"), "EclipseClientEnabled", tr("On"), tr("Off"));
    addChoice(tr("Eclipse Client Beta"), tr("Load test versions of the Eclipse Client before they are released"), "EclipseClientBeta", tr("On"), tr("Off"));
}

QVBoxLayout* AuraSettingsPage::addCard(const QString& title, const QString& hint)
{
    auto* card = Aura::createFrame("auraCard");
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 11, 14, 13);
    layout->setSpacing(9);
    layout->addWidget(new CardHeader(title, hint));
    auto* controls = new QVBoxLayout;
    controls->setSpacing(9);
    layout->addLayout(controls);
    // Next to a higher card, the title stays at the top
    layout->addStretch(1);

    m_grid->addWidget(card, m_cards / 2, m_cards % 2);
    m_cards++;
    return controls;
}

void AuraSettingsPage::addChoice(const QString& title,
                                 const QString& hint,
                                 const QString& setting,
                                 const QString& on,
                                 const QString& off,
                                 bool inverted)
{
    auto* layout = addCard(title, hint);
    auto* row = new FlowLayout(16, 8);
    auto* group = new QButtonGroup(m_essentials);
    const bool active = APPLICATION->settings()->get(setting).toBool() != inverted;
    for (const bool value : { true, false }) {
        auto* button = new QRadioButton(value ? on : off);
        button->setObjectName("auraRadio");
        button->setCursor(Qt::PointingHandCursor);
        button->setChecked(value == active);
        group->addButton(button, value ? 1 : 0);
        row->addWidget(button);
    }
    layout->addLayout(row);
    connect(group, &QButtonGroup::idClicked, this,
            [setting, inverted](int id) { APPLICATION->settings()->set(setting, (id == 1) != inverted); });
}

void AuraSettingsPage::addButton(const QString& title, const QString& hint, const QString& text, QAction* action)
{
    auto* layout = addCard(title, hint);
    auto* button = createButton(text);
    connect(button, &QPushButton::clicked, action, &QAction::trigger);
    layout->addWidget(button, 0, Qt::AlignLeft);
}

void AuraSettingsPage::addMemory()
{
    auto* layout = addCard(tr("Allocated RAM"), tr("Most memory (MB) the game may use"));
    const int current = APPLICATION->settings()->get("MaxMemAlloc").toInt();
    const int total = std::max<int>({ static_cast<int>(HardwareInfo::totalRamMiB()), current, 1024 });

    auto* row = new QHBoxLayout;
    row->setSpacing(12);
    auto* number = createNumber(512, total, current);
    auto* slider = new NoWheel<QSlider>(Qt::Horizontal);
    slider->setObjectName("auraSlider");
    slider->setRange(512, total);
    slider->setSingleStep(128);
    slider->setPageStep(512);
    slider->setValue(current);
    row->addWidget(number);
    row->addWidget(slider, 1);
    layout->addLayout(row);

    const auto save = [](int value) {
        auto* settings = APPLICATION->settings();
        settings->set("MaxMemAlloc", value);
        if (settings->get("MinMemAlloc").toInt() > value) {
            settings->set("MinMemAlloc", value);
        }
    };
    connect(slider, &QSlider::valueChanged, this, [number, slider, save](int value) {
        value = std::max(512, value / 128 * 128);
        number->setText(QString::number(value));
        // While dragging this would write the settings file over and over
        if (!slider->isSliderDown()) {
            save(value);
        }
    });
    connect(slider, &QSlider::sliderReleased, this, [number, save] { save(number->text().toInt()); });
    connect(number, &QLineEdit::editingFinished, this, [number, slider, save] {
        const int value = number->text().toInt();
        const QSignalBlocker blocker(slider);
        slider->setValue(value);
        save(value);
    });
}

void AuraSettingsPage::addInstanceFolder()
{
    auto* layout = addCard(tr("Minecraft Path"), tr("Where your instances are"));
    auto* row = new QHBoxLayout;
    auto* line = new PathLine(QDir(APPLICATION->settings()->get("InstanceDir").toString()).absolutePath());
    line->setFixedHeight(30);
    row->addWidget(line, 1);
    // Changing it needs the checks of the regular settings
    auto* change = createButton(tr("Change"));
    connect(change, &QPushButton::clicked, this, [this] { showPage("launcher-settings"); });
    row->addWidget(change);
    layout->addLayout(row);
}

void AuraSettingsPage::addJvmArgs()
{
    auto* layout = addCard(tr("JVM Args"), tr("Additional JVM launch arguments"));
    auto* line = new QLineEdit(APPLICATION->settings()->get("JvmArgs").toString());
    line->setObjectName("auraLine");
    line->setFixedHeight(30);
    line->setPlaceholderText(tr("No Args"));
    connect(line, &QLineEdit::editingFinished, this, [line] { APPLICATION->settings()->set("JvmArgs", line->text().trimmed()); });
    layout->addWidget(line);
}

void AuraSettingsPage::addResolution()
{
    auto* layout = addCard(tr("Resolution"), tr("Resolution the game will launch with"));
    auto* row = new QHBoxLayout;
    const auto add = [&](const QString& setting) {
        auto* number = createNumber(1, 16384, APPLICATION->settings()->get(setting).toInt());
        connect(number, &QLineEdit::editingFinished, this,
                [number, setting] { APPLICATION->settings()->set(setting, number->text().toInt()); });
        row->addWidget(number);
    };
    add("MinecraftWinWidth");
    row->addWidget(Aura::createLabel(QStringLiteral("×"), "auraHint"));
    add("MinecraftWinHeight");
    row->addStretch();
    layout->addLayout(row);
}

void AuraSettingsPage::addTheme()
{
    auto* layout = addCard(tr("Theme"), tr("Noctalia uses the colors your system has now"));
    auto* combo = createCombo();
    const auto current = APPLICATION->settings()->get("AuraApplicationTheme").toString();
    for (auto* theme : APPLICATION->themeManager()->getValidApplicationThemes()) {
        // The other ones do not change how this window looks
        if (theme->id() == "aura" || theme->id() == NoctaliaTheme::ID) {
            combo->addItem(theme->name(), theme->id());
        }
    }
    combo->setCurrentIndex(combo->findData(current));
    connect(combo, &QComboBox::activated, this, [combo](int index) {
        const auto id = combo->itemData(index).toString();
        APPLICATION->settings()->set("AuraApplicationTheme", id);
        APPLICATION->themeManager()->setApplicationTheme(id);
    });
    layout->addWidget(combo, 0, Qt::AlignLeft);
}

void AuraSettingsPage::addLanguage()
{
    auto* layout = addCard(tr("Language"), tr("Launcher language"));
    auto* combo = createCombo();
    auto* translations = APPLICATION->translations();
    for (int row = 0; row < translations->rowCount(); row++) {
        const auto index = translations->index(row, 0);
        combo->addItem(index.data().toString(), index.data(Qt::UserRole));
    }
    combo->setCurrentIndex(translations->selectedIndex().row());
    connect(combo, &QComboBox::activated, this, [combo](int index) {
        const auto key = combo->itemData(index).toString();
        APPLICATION->translations()->selectLanguage(key);
        APPLICATION->translations()->updateLanguage(key);
        APPLICATION->settings()->set("Language", key);
    });
    layout->addWidget(combo, 0, Qt::AlignLeft);
}

void AuraSettingsPage::addLogViewer()
{
    auto* layout = addCard(tr("Log Viewer"), tr("When to open it by itself"));
    auto* combo = createCombo();
    combo->addItems({ tr("Never"), tr("When the game crashes"), tr("When the game starts") });
    auto* settings = APPLICATION->settings();
    combo->setCurrentIndex(settings->get("ShowConsole").toBool() ? 2 : settings->get("ShowConsoleOnError").toBool() ? 1 : 0);
    connect(combo, &QComboBox::activated, this, [settings](int index) {
        settings->set("ShowConsole", index == 2);
        settings->set("ShowConsoleOnError", index >= 1);
    });
    layout->addWidget(combo, 0, Qt::AlignLeft);
}

void AuraSettingsPage::addSandbox()
{
    QString reason;
    const bool works = SandboxLaunch::available(&reason);
    {
        auto* layout = addCard(tr("Sandbox"),
                               tr("Runs the game isolated from your computer: mods only see the instance folder, not your "
                                  "files, browser or launcher accounts"));
        auto* row = new FlowLayout(16, 8);
        auto* group = new QButtonGroup(m_essentials);
        const bool active = APPLICATION->settings()->get("SandboxEnabled").toBool();
        for (const bool value : { true, false }) {
            auto* button = new QRadioButton(value ? tr("On") : tr("Off"));
            button->setObjectName("auraRadio");
            button->setCursor(Qt::PointingHandCursor);
            button->setChecked(value == active);
            group->addButton(button, value ? 1 : 0);
            row->addWidget(button);
        }
        layout->addLayout(row);
        auto* status = Aura::createLabel(works ? tr("Works on this computer.") : tr("Unavailable: %1").arg(reason), "auraHint");
        status->setWordWrap(true);
        layout->addWidget(status);
        connect(group, &QButtonGroup::idClicked, this, [](int id) { APPLICATION->settings()->set("SandboxEnabled", id == 1); });
    }
    addChoice(tr("Internet"), tr("Let the game connect to servers and download skins"), "SandboxNetwork", tr("On"), tr("Off"));
    addChoice(tr("Downloads Folder"), tr("Let the game read your Downloads folder, to import packs and skins"), "SandboxDownloads",
              tr("On"), tr("Off"));
    addChoice(tr("Documents Folder"), tr("Let the game read your Documents folder"), "SandboxDocuments", tr("On"), tr("Off"));
    {
        auto* layout = addCard(tr("Shared Folders"), tr("Other folders the game may read and change"));
        const auto paths = APPLICATION->settings()->get("SandboxExtraPaths").toStringList();
        auto* list = Aura::createLabel(paths.isEmpty() ? tr("None") : paths.join("\n"), "auraHint");
        list->setWordWrap(true);
        list->setTextInteractionFlags(Qt::TextSelectableByMouse);
        layout->addWidget(list);
        auto* row = new QHBoxLayout;
        auto* add = createButton(tr("Add Folder"));
        connect(add, &QPushButton::clicked, this, [this] {
            const QString folder = QFileDialog::getExistingDirectory(this, tr("Folder the game may use"));
            if (folder.isEmpty()) {
                return;
            }
            auto paths = APPLICATION->settings()->get("SandboxExtraPaths").toStringList();
            if (!paths.contains(folder)) {
                paths << folder;
                APPLICATION->settings()->set("SandboxExtraPaths", paths);
            }
            rebuildEssentials();
        });
        row->addWidget(add);
        if (!paths.isEmpty()) {
            auto* clear = createButton(tr("Remove All"));
            connect(clear, &QPushButton::clicked, this, [this] {
                APPLICATION->settings()->set("SandboxExtraPaths", QStringList());
                rebuildEssentials();
            });
            row->addWidget(clear);
        }
        row->addStretch();
        layout->addLayout(row);
    }
}
