#pragma once

#include "Controller.h"
#include "HistoryStore.h"
#include "Widgets.h"

#include <QListView>

class QStandardItemModel;

class RecordingsPage : public QWidget {
    Q_OBJECT
public:
    RecordingsPage(Controller& controller, HistoryStore& store, QWidget* parent = nullptr);
    void showMessage(Banner::Level level, const QString& text);
    void select(const QString& path);

protected:
    void showEvent(QShowEvent*) override;
    void hideEvent(QHideEvent*) override;

private:
    void rebuild();
    void updateButtons();
    QString current() const;
    void play();
    void rename();
    void remove();
    void openFolder();

    Controller& controller_;
    HistoryStore& store_;
    Banner* banner_;
    QListView* list_;
    QStandardItemModel* model_;
    QLabel* empty_;
    QLabel* total_;
    QWidget* actions_;
    QPushButton* convert_;
};
