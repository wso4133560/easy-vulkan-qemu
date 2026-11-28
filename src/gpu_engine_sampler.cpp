#include "gpu_engine_sampler.h"

#include <QDateTime>
#include <QJsonObject>
#include <QRegularExpression>

#include <cmath>
#include <limits>
#include <utility>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <pdh.h>
#include <pdhmsg.h>

#include <vector>
#endif

namespace launcher {
namespace {

bool validPid(qint64 pid)
{
    return pid > 0 && pid <= std::numeric_limits<quint32>::max();
}

QString instancePrefix(qint64 pid)
{
    return QStringLiteral("pid_%1_").arg(pid);
}

bool validPercent(double percent)
{
    return std::isfinite(percent) && percent >= 0.0 && percent <= 100.0;
}

void report(QString *error, const QString &message)
{
    if (error) {
        *error = message;
    }
}

#ifdef Q_OS_WIN
QString pdhError(const QString &operation, PDH_STATUS status)
{
    return QStringLiteral("Windows GPU Engine %1失败（PDH 0x%2）。")
        .arg(operation).arg(static_cast<quint32>(status), 8, 16, QLatin1Char('0'));
}
#endif

} // namespace

struct GpuEngineSampler::Query {
#ifdef Q_OS_WIN
    HMODULE library = LoadLibraryExW(L"pdh.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    PDH_HQUERY handle = nullptr;
    PDH_HCOUNTER counter = nullptr;
    decltype(&PdhCloseQuery) closeQuery = nullptr;
    decltype(&PdhCollectQueryDataWithTime) collect = nullptr;
    decltype(&PdhGetFormattedCounterArrayW) readArray = nullptr;
    LONGLONG lastStamp = 0;
    qint64 pid = 0;
    QString prefix;

    template <typename Function>
    Function resolve(const char *name) const
    {
        const auto address = reinterpret_cast<QFunctionPointer>(GetProcAddress(library, name));
        return reinterpret_cast<Function>(address);
    }

    ~Query()
    {
        if (handle) {
            closeQuery(handle);
        }
        if (library) {
            FreeLibrary(library);
        }
    }
#endif
};

GpuEngineSampler::GpuEngineSampler() = default;
GpuEngineSampler::~GpuEngineSampler() = default;

bool GpuEngineSampler::open(qint64 pid, QString *error)
{
    close();
    if (!validPid(pid)) {
        report(error, QStringLiteral("GPU Engine 采样需要有效的 Windows 进程 PID。"));
        return false;
    }
#ifdef Q_OS_WIN
    auto query = std::make_unique<Query>();
    if (!query->library) {
        report(error, QStringLiteral("无法从 Windows 系统目录加载 pdh.dll（错误 %1）。").arg(GetLastError()));
        return false;
    }
    const auto openQuery = query->resolve<decltype(&PdhOpenQueryW)>("PdhOpenQueryW");
    const auto addCounter = query->resolve<decltype(&PdhAddEnglishCounterW)>("PdhAddEnglishCounterW");
    query->closeQuery = query->resolve<decltype(&PdhCloseQuery)>("PdhCloseQuery");
    query->collect = query->resolve<decltype(&PdhCollectQueryDataWithTime)>("PdhCollectQueryDataWithTime");
    query->readArray = query->resolve<decltype(&PdhGetFormattedCounterArrayW)>("PdhGetFormattedCounterArrayW");
    if (!openQuery || !addCounter || !query->closeQuery || !query->collect || !query->readArray) {
        report(error, QStringLiteral("Windows PDH 缺少 GPU Engine 采样所需的函数。"));
        return false;
    }
    PDH_STATUS status = openQuery(nullptr, 0, &query->handle);
    if (status != ERROR_SUCCESS) {
        report(error, pdhError(QStringLiteral("打开查询"), status));
        return false;
    }
    status = addCounter(query->handle, L"\\GPU Engine(*)\\Utilization Percentage", 0, &query->counter);
    if (status != ERROR_SUCCESS) {
        report(error, pdhError(QStringLiteral("添加计数器"), status));
        return false;
    }
    // GPU usage is a rate. An instance can first appear after this baseline.
    status = query->collect(query->handle, &query->lastStamp);
    if (status != ERROR_SUCCESS && status != static_cast<PDH_STATUS>(PDH_NO_DATA)) {
        report(error, pdhError(QStringLiteral("采集基线"), status));
        return false;
    }
    query->pid = pid;
    query->prefix = instancePrefix(pid);
    m_query = std::move(query);
    report(error, {});
    return true;
#else
    report(error, QStringLiteral("GPU Engine 性能计数器需要 Windows PDH。"));
    return false;
#endif
}

QJsonArray GpuEngineSampler::sample(QString *error)
{
#ifdef Q_OS_WIN
    if (!m_query) {
        report(error, QStringLiteral("Windows GPU Engine 采样查询尚未打开。"));
        return {};
    }
    LONGLONG stamp = 0;
    PDH_STATUS status = m_query->collect(m_query->handle, &stamp);
    // Live PDH timestamps can use local wall time. Capture host UTC alongside
    // the collection and only use the native stamp to detect duplicate data.
    const QString utc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    if (status != ERROR_SUCCESS) {
        report(error, pdhError(QStringLiteral("采集"), status));
        return {};
    }
    if (stamp == m_query->lastStamp) {
        report(error, QStringLiteral("Windows GPU Engine 尚无新的采样时刻。"));
        return {};
    }
    m_query->lastStamp = stamp;

    const DWORD format = PDH_FMT_DOUBLE | PDH_FMT_NOCAP100;
    constexpr auto moreData = static_cast<PDH_STATUS>(PDH_MORE_DATA);
    std::vector<PDH_FMT_COUNTERVALUE_ITEM_W> items;
    DWORD count = 0;
    for (int attempt = 0; attempt < 3; ++attempt) {
        DWORD bytes = 0;
        status = m_query->readArray(m_query->counter, format, &bytes, &count, nullptr);
        if (status != moreData || bytes == 0) {
            break;
        }
        items.resize((static_cast<size_t>(bytes) + sizeof(items[0]) - 1) / sizeof(items[0]));
        status = m_query->readArray(m_query->counter, format, &bytes, &count, items.data());
        // PDH requires a new size probe if the array outgrows a nonempty buffer.
        if (status != moreData) {
            break;
        }
    }
    if (status != ERROR_SUCCESS) {
        report(error, pdhError(QStringLiteral("读取引擎数据"), status));
        return {};
    }
    QJsonArray rows;
    int invalid = 0;
    for (size_t i = 0; i < count && i < items.size(); ++i) {
        const auto &item = items[i];
        const QString engine = QString::fromWCharArray(item.szName);
        if (!engine.startsWith(m_query->prefix, Qt::CaseInsensitive)) {
            continue;
        }
        const auto &value = item.FmtValue;
        if ((value.CStatus != PDH_CSTATUS_VALID_DATA && value.CStatus != PDH_CSTATUS_NEW_DATA)
            || !validPercent(value.doubleValue)) {
            ++invalid;
            continue;
        }
        rows.append(QJsonObject{{QStringLiteral("utc"), utc}, {QStringLiteral("pid"), m_query->pid},
                                {QStringLiteral("engine"), engine}, {QStringLiteral("percent"), value.doubleValue}});
    }
    if (invalid) {
        report(error, QStringLiteral("PID %1 的 %2 个 GPU Engine 计数器本次无有效读数。").arg(m_query->pid).arg(invalid));
    } else if (rows.isEmpty()) {
        report(error, QStringLiteral("本次 Windows GPU Engine 采样未发现 PID %1 的引擎实例。").arg(m_query->pid));
    } else {
        report(error, {});
    }
    return rows;
#else
    report(error, QStringLiteral("GPU Engine 性能计数器需要 Windows PDH。"));
    return {};
#endif
}

void GpuEngineSampler::close()
{
    m_query.reset();
}

bool GpuEngineSampler::hasComputeActivity(const QJsonArray &samples, qint64 pid)
{
    if (!validPid(pid)) {
        return false;
    }
    const QString prefix = instancePrefix(pid);
    static const QRegularExpression computeType(
        QStringLiteral("_engtype_(?:high[ _]priority[ _])?compute(?:[ _]?[0-9]+)?(?:#[0-9]+)?\\z"),
        QRegularExpression::CaseInsensitiveOption);
    QDateTime first;
    for (const QJsonValue &sample : samples) {
        const QJsonObject row = sample.toObject();
        const QString engine = row.value(QStringLiteral("engine")).toString();
        const double percent = row.value(QStringLiteral("percent")).toDouble(-1);
        if (row.value(QStringLiteral("pid")).toInteger(-1) != pid
            || !engine.startsWith(prefix, Qt::CaseInsensitive)
            || !validPercent(percent) || percent == 0.0 || !computeType.match(engine).hasMatch()) {
            continue;
        }
        const auto instant = QDateTime::fromString(row.value(QStringLiteral("utc")).toString(), Qt::ISODateWithMs);
        if (!instant.isValid() || instant.timeSpec() == Qt::LocalTime) {
            continue;
        }
        if (first.isValid() && instant != first) {
            return true;
        }
        first = instant;
    }
    return false;
}

} // namespace launcher
