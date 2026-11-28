#pragma once

#include <QJsonArray>
#include <QString>

#include <memory>

namespace launcher {

class GpuEngineSampler final {
    Q_DISABLE_COPY_MOVE(GpuEngineSampler)

public:
    GpuEngineSampler();
    ~GpuEngineSampler();

    // Opening a PID starts a fresh rate-counter baseline. Each call to sample
    // returns this collection's valid engine rows and any collection diagnostic.
    bool open(qint64 pid, QString *error = nullptr);
    QJsonArray sample(QString *error = nullptr);
    void close();

    static bool hasComputeActivity(const QJsonArray &samples, qint64 pid);

private:
    struct Query;
    std::unique_ptr<Query> m_query;
};

} // namespace launcher
