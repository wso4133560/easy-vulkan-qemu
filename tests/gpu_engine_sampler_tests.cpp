#include "gpu_engine_sampler.h"

#include <QJsonObject>
#include <QTest>

#include <limits>
#include <type_traits>

using launcher::GpuEngineSampler;

namespace {

const QString firstUtc = QStringLiteral("2026-11-26T13:52:44.898Z");
const QString secondUtc = QStringLiteral("2026-11-26T13:52:45.934Z");

QString instance(const QString &engineType, qint64 pid = 7356)
{
    return QStringLiteral("pid_%1_luid_0x00000000_0x0000fc82_phys_0_eng_2_engtype_%2")
        .arg(pid).arg(engineType);
}

QJsonObject computeSample(const QString &utc)
{
    return {{QStringLiteral("utc"), utc},
            {QStringLiteral("pid"), 7356},
            {QStringLiteral("engine"), instance(QStringLiteral("Compute 0"))},
            {QStringLiteral("percent"), 71.28}};
}

} // namespace

static_assert(!std::is_copy_constructible_v<GpuEngineSampler>);
static_assert(!std::is_copy_assignable_v<GpuEngineSampler>);

class GpuEngineSamplerTests final : public QObject {
    Q_OBJECT

private slots:
    void recognizesComputeActivity_data();
    void recognizesComputeActivity();
    void evaluatesOnlyCurrentCapture();
    void reportsUnavailableDataAndReleasesQuery();
};

void GpuEngineSamplerTests::recognizesComputeActivity_data()
{
    QTest::addColumn<QString>("field");
    QTest::addColumn<QJsonValue>("value");
    QTest::addColumn<bool>("qualifies");
    const QString engine = QStringLiteral("engine");
    const QString utc = QStringLiteral("utc");
    const QString pid = QStringLiteral("pid");
    const QString percent = QStringLiteral("percent");

    QTest::newRow("compute") << engine << QJsonValue(instance(QStringLiteral("Compute"))) << true;
    QTest::newRow("driver-index") << engine << QJsonValue(instance(QStringLiteral("compute_1"))) << true;
    QTest::newRow("high-priority") << engine
        << QJsonValue(instance(QStringLiteral("High Priority Compute"))) << true;
    QTest::newRow("small-positive") << percent << QJsonValue(0.0001) << true;
    QTest::newRow("two-engines-one-instant") << utc << QJsonValue(firstUtc) << false;
    QTest::newRow("same-instant-zone-offset") << utc
        << QJsonValue(QStringLiteral("2026-11-26T14:52:44.898+01:00")) << false;
    QTest::newRow("invalid-timestamp") << utc << QJsonValue(QStringLiteral("yesterday")) << false;
    QTest::newRow("missing-time-zone") << utc
        << QJsonValue(QStringLiteral("2026-11-26T13:52:45.934")) << false;
    QTest::newRow("copy") << engine << QJsonValue(instance(QStringLiteral("Copy"))) << false;
    QTest::newRow("3d") << engine << QJsonValue(instance(QStringLiteral("3D"))) << false;
    QTest::newRow("compute-substring") << engine
        << QJsonValue(instance(QStringLiteral("NonCompute"))) << false;
    QTest::newRow("pid-prefix-collision") << engine
        << QJsonValue(instance(QStringLiteral("Compute 0"), 73560)) << false;
    QTest::newRow("other-row-pid") << pid << QJsonValue(73560) << false;
    QTest::newRow("fractional-row-pid") << pid << QJsonValue(7356.5) << false;
    QTest::newRow("pid-as-text") << pid << QJsonValue(QStringLiteral("7356")) << false;
    QTest::newRow("idle") << percent << QJsonValue(0) << false;
    QTest::newRow("negative") << percent << QJsonValue(-1) << false;
    QTest::newRow("above-engine-capacity") << percent << QJsonValue(100.1) << false;
    QTest::newRow("percent-as-text") << percent << QJsonValue(QStringLiteral("90")) << false;
    QTest::newRow("missing-counter") << percent << QJsonValue() << false;
    QTest::newRow("nan") << percent << QJsonValue(std::numeric_limits<double>::quiet_NaN()) << false;
    QTest::newRow("infinity") << percent << QJsonValue(std::numeric_limits<double>::infinity()) << false;
}

void GpuEngineSamplerTests::recognizesComputeActivity()
{
    QFETCH(QString, field);
    QFETCH(QJsonValue, value);
    QFETCH(bool, qualifies);
    QJsonObject second = computeSample(secondUtc);
    second.insert(QStringLiteral("engine"), instance(QStringLiteral("Compute 1")));
    second.insert(field, value);
    QCOMPARE(GpuEngineSampler::hasComputeActivity({computeSample(firstUtc), second}, 7356), qualifies);
}

void GpuEngineSamplerTests::evaluatesOnlyCurrentCapture()
{
    const QJsonArray capture{computeSample(firstUtc), computeSample(secondUtc)};
    QVERIFY(GpuEngineSampler::hasComputeActivity(capture, 7356));
    QVERIFY(!GpuEngineSampler::hasComputeActivity(capture, 735));
    QVERIFY(!GpuEngineSampler::hasComputeActivity({computeSample(secondUtc)}, 7356));
    QVERIFY(!GpuEngineSampler::hasComputeActivity({}, 7356));
}

void GpuEngineSamplerTests::reportsUnavailableDataAndReleasesQuery()
{
    GpuEngineSampler sampler;
    QString error;
    QVERIFY(sampler.sample(&error).isEmpty());
    QVERIFY(!error.isEmpty());
    const QString closedQueryError = error;

    // No Windows process can own this PID. Machines without GPU Engine counters
    // can report their absence while opening or while reading the wildcard.
    const auto absentPid = std::numeric_limits<quint32>::max();
    const bool opened = sampler.open(absentPid, &error);
    QCOMPARE(error.isEmpty(), opened);
    error.clear();
    QVERIFY(sampler.sample(&error).isEmpty());
    QVERIFY(!error.isEmpty());

    // Replacing an open query with an invalid target must discard its baseline.
    error.clear();
    QVERIFY(!sampler.open(0, &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(sampler.sample(&error).isEmpty());
    QCOMPARE(error, closedQueryError);
    sampler.close();
    sampler.close();
    error.clear();
    QVERIFY(sampler.sample(&error).isEmpty());
    QCOMPARE(error, closedQueryError);
    QVERIFY(!sampler.open(qint64(absentPid) + 1, nullptr));
    QVERIFY(sampler.sample(nullptr).isEmpty());
}

QTEST_APPLESS_MAIN(GpuEngineSamplerTests)

#include "gpu_engine_sampler_tests.moc"
