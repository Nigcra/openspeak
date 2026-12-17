#pragma once

#include <QFrame>
#include <QWidget>

#include <chrono>
#include <optional>
#include <vector>

#include "app/connection_stats.hpp"

class QLabel;

namespace openspeak::app {

class Connection;
class ConnectionStats;

/// A row of small bars, one per second, the newest on the right.
class TrafficGraph : public QWidget {
    Q_OBJECT

public:
    explicit TrafficGraph(QWidget* parent = nullptr);

    /// What each bar shows, and the colour of a value.
    struct Bar {
        std::optional<double> value;  ///< Empty where nothing was measured.
        QColor color;
    };
    /// `top` is the value that fills the height.
    void setBars(std::vector<Bar> bars, double top);

    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    std::vector<Bar> bars_;
    double top_ = 1;
};

/// The state of the connection in numbers, opened from a button: loss in both directions,
/// idle time, files and video, each with the last minute.
class ConnectionStatus : public QFrame {
    Q_OBJECT

public:
    ConnectionStatus(ConnectionStats& stats, Connection& connection, QWidget* parent = nullptr);

    /// Opens above `anchor`, right-aligned with it, or below if there is no room.
    void popUp(QWidget* anchor);

    /// Texts as shown, also for the tooltip of the button.
    static QString lossText(std::optional<double> loss);
    /// Average and spread, such as "12 ms ± 0.5".
    static QString pingText(std::optional<PingTimes> ping);
    static QString kbpsText(double kbps);
    static QString rateText(double bytesPerSecond);
    static QString durationText(std::chrono::seconds duration);

protected:
    void changeEvent(QEvent* event) override;

private:
    struct Row {
        QWidget* widget = nullptr;
        QLabel* icon = nullptr;
        QLabel* name = nullptr;
        QLabel* value = nullptr;
        TrafficGraph* graph = nullptr;
        QString iconName;
    };
    Row addRow(const QString& iconName, const QString& name, bool graph = true);
    void refresh();
    void dress();

    ConnectionStats& stats_;
    Connection& connection_;
    QLabel* title_;
    Row lossIn_;
    Row lossOut_;
    Row ping_;
    Row idle_;
    Row filesIn_;
    Row filesOut_;
    Row screen_;
    Row camera_;
    Row videoIn_;
};

}  // namespace openspeak::app
