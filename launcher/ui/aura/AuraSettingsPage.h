// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <QList>
#include <QPointer>
#include <QWidget>

class PageContainer;
class QAction;
class QButtonGroup;
class QGridLayout;
class QLabel;
class QPushButton;
class QScrollArea;
class QVBoxLayout;

/// The settings people change most, and next to them all the pages of the regular settings window
class AuraSettingsPage : public QWidget {
    Q_OBJECT
   public:
    AuraSettingsPage(QAction* allSettings, QAction* repair, QAction* licenses, QWidget* parent = nullptr);

    /// Saves what the regular pages changed. If one of them refuses, returns false, and everything stays open.
    bool saveAndClose();

   protected:
    void changeEvent(QEvent* event) override;

   private:
    void createChips();
    /// Essentials if the ID is empty
    void showPage(const QString& id);
    void checkChip(const QString& id);
    void createContainer(const QString& id);
    void createEssentials();
    void removeEssentials();
    void rebuildEssentials();
    void retranslate();
    bool save(bool close);

    /// Returns where the controls of the new card go
    QVBoxLayout* addCard(const QString& title, const QString& hint);
    void addChoice(const QString& title,
                   const QString& hint,
                   const QString& setting,
                   const QString& on,
                   const QString& off,
                   bool inverted = false);
    void addButton(const QString& title, const QString& hint, const QString& text, QAction* action);

    void addMemory();
    void addInstanceFolder();
    void addJvmArgs();
    void addResolution();
    void addTheme();
    void addLanguage();
    void addLogViewer();
    void addSandbox();

    QAction* m_repair;
    QAction* m_licenses;

    QLabel* m_title = nullptr;
    QWidget* m_chipRow = nullptr;
    QButtonGroup* m_chips = nullptr;
    /// In the order of the chips. The first one is Essentials, which has no ID.
    QList<QString> m_pageIds;
    QPushButton* m_saveButton = nullptr;
    QVBoxLayout* m_layout = nullptr;

    /// The regular pages load everything when created, and write all of it when saved. So they only exist while Essentials does not.
    QPointer<PageContainer> m_container;
    QPointer<QScrollArea> m_essentials;
    /// What the card view shows: Essentials when empty, or the sandbox
    QString m_cardsPage;
    bool m_saving = false;
    bool m_retranslating = false;

    QGridLayout* m_grid = nullptr;
    int m_cards = 0;
};
