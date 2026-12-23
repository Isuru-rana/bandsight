// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QMainWindow>
#include <QSet>
#include <QString>
#include <QPointer>
#include <QThread>

#include "about.h"
#include "frame_types.h"
#include "period.h"

class QCloseEvent;
class QLabel;
class QTimer;

namespace bandsight::gui {

class GraphTab;
class HistoryStore;
class IfaceTab;
class QuotaBar;
class SettingsDialog;
class UsageTab;
class LiveClient;
class TrayIcon;

// Glue, and nothing else: every decision it makes lives in a component it is
// connecting (spec §4.4). The two paths it joins are deliberately asymmetric -
// live frames arrive on this thread, history answers arrive from a worker one.
class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    // Both paths are constructor arguments purely so tests can point them at a
    // fixture socket and a fixture database. Nothing reads them from anywhere
    // else and there is no settings file.
    explicit MainWindow(
        QString socket_path = QStringLiteral("/run/bandsightd/sock"),
        QString db_path = QStringLiteral("/var/lib/bandsight/bandsight.db"),
        QWidget* parent = nullptr);
    ~MainWindow() override;

    // Test-only, same rationale as GraphTab's line accessors: the wiring IS this
    // class, and none of it is observable from outside otherwise.
    QString bannerText() const;   // empty when the banner is hidden
    GraphTab* graphTab() const { return graph_; }
    IfaceTab* ifaceTab() const { return ifaces_; }
    UsageTab* usageTab() const { return usage_; }
    QuotaBar* quotaBar() const { return quota_; }
    HistoryStore* historyStore() const { return history_; }
    LiveClient* liveClient() const { return live_; }
    TrayIcon* trayIcon() const { return tray_; }
    SettingsDialog* settingsDialog() const;
    void openSettings();

    // Test-only, same rationale as LiveClient::setRetryInterval: the close
    // behaviour branches on whether a system tray exists, and under the
    // offscreen platform QSystemTrayIcon::isSystemTrayAvailable() reports
    // whatever that platform happens to report - which is not the desktop the
    // branch is about. Injecting it is the only way to test both sides.
    void setTrayAvailable(bool v) { tray_available_ = v; }

protected:
    void closeEvent(QCloseEvent* e) override;
    void showEvent(QShowEvent* e) override;
    void changeEvent(QEvent* e) override;
    bool eventFilter(QObject* o, QEvent* e) override;

private:
    bool isSeen() const;
    void onRefreshTick();             // refreshes, or when unseen marks stale_
    void catchUp();                   // refreshes if a tick was missed unseen
    void updateBanner();
    void onHello(const HelloInfo& h);
    void startOpen();                 // idempotent; the only caller of open()
    void refreshFromHistory();        // totals, plus series when not on the ring
    void requestSeries(Period p, QSet<int> ifindexes, qint64 now);
    // Pushes fixed_periods(first_ts_, now, cycle_day_) to both tabs when it
    // differs from what they hold: a new first sample, a renewal day changed in
    // Settings, or a month rolling over while the window is open.
    void rebuildPeriods();
    // "Choose dates…" from either tab: the window, its live total, and on Show
    // the range pushed to both tabs.
    void chooseDates();
    void applyVisible(QSet<int> v);

    LiveClient* live_;
    QThread history_thread_;
    HistoryStore* history_;           // lives on history_thread_, unparented
    QLabel* banner_;
    GraphTab* graph_;
    IfaceTab* ifaces_;
    UsageTab* usage_;
    QuotaBar* quota_;
    // Held only while the modeless dialog is open, so the daemon's answer can
    // be shown next to the value that caused it.
    QPointer<SettingsDialog> settings_;
    // A daemon that predates set_config ignores the command entirely: the write
    // succeeds, no reply is ever sent, and without this the dialog waits
    // forever showing nothing. Spec §6 documents the same hazard for a command
    // sent without its newline.
    QTimer* config_reply_timeout_;
    QTimer* refresh_;
    bool stale_ = false;              // a tick passed while nobody could see
    int unseen_ticks_ = 0;
    TrayIcon* tray_;
    QString db_path_;
    DaemonInfo daemon_;               // from the last hello, for About
    QSet<int> visible_;
    // The window the outstanding totals queries were issued for. Shared by the
    // interface and application tables: refreshFromHistory dispatches both in
    // the same call, so one field covers both replies.
    // The window the outstanding totals query was issued for. The reply does not
    // carry it, and the header must name the period the numbers actually cover -
    // not whichever window the combo happens to be on when they land.
    Period totals_period_ = Period::rolling(Window::FiveMin);
    // The period list: the oldest sample (0 = none yet) and the cap's renewal
    // day, and what the tabs were last given.
    qint64 first_ts_ = 0;
    int cycle_day_ = 1;
    QVector<Period> fixed_;
    // A past cycle or all time does not change between timer ticks, so its
    // totals and series are asked for once per period and selection. Empty
    // while a rolling window or this month is on screen.
    QString fixed_issued_;
    // A sub-range chosen on the timeline. {0,0} means the whole window, which is
    // the only state the rest of the code knows about - a selection changes what
    // the totals cover, never how they are asked for.
    qint64 sel_from_ = 0;
    qint64 sel_to_ = 0;
    bool db_open_ = false;            // gates every query (see requestSeries)
    bool open_requested_ = false;
    bool history_failed_ = false;
    int pending_series_ = 0;
    // Totals replies carry no period. Each refresh is a numbered round, and
    // only the newest round's replies are shown: an older one's would appear
    // under the newer period's name.
    int totals_round_ = 0;            // the newest one asked for
    int arriving_round_ = 0;          // the one whose replies are arriving
    bool totalsCurrent() const { return arriving_round_ == totals_round_; }
    bool tray_available_;             // see setTrayAvailable; read by closeEvent
};

}  // namespace bandsight::gui
