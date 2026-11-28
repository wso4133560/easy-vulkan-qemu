#pragma once

#include <QFutureWatcher>
#include <QJsonObject>
#include <QObject>

namespace launcher {

struct VmProfile;

class RuntimeCheck final : public QObject {
    Q_OBJECT

public:
    explicit RuntimeCheck(QObject *parent = nullptr);
    ~RuntimeCheck() override;

    void start(const VmProfile &profile);
    void cancel();
    bool running() const;

signals:
    void finished(const QJsonObject &result);

private:
    QFutureWatcher<QJsonObject> *m_watcher = nullptr;
};

} // namespace launcher
