#include "vm_profile.h"
#include "vm_session.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaEnum>
#include <QSocketNotifier>

#include <cerrno>
#include <memory>
#include <unistd.h>
#include <vector>

namespace {
using launcher::VmProfile;
using launcher::VmProfileStore;
using launcher::VmSession;
using State = VmSession::State;

struct ManagedVm {
    VmProfile profile;
    VmSession session;
    qint64 logSequence = 0;
    bool forceStopping = false;
};

QJsonArray availableActions(const ManagedVm &vm)
{
    if (vm.forceStopping) return {};
    const auto &session = vm.session;
    if (!session.isActive()) return {QStringLiteral("start")};
    QJsonArray actions{QStringLiteral("force-stop")};
    const auto state = session.state();
    if (state == State::Running && session.canExecute(QStringLiteral("stop"))) {
        actions.append(QStringLiteral("pause"));
    }
    if (state == State::Paused && session.canExecute(QStringLiteral("cont"))) {
        actions.append(QStringLiteral("resume"));
    }
    if ((state == State::Running || state == State::Paused)
        && session.canExecute(QStringLiteral("system_powerdown"))
        && (state != State::Paused || session.canExecute(QStringLiteral("cont")))) {
        actions.append(QStringLiteral("shutdown"));
    }
    return actions;
}

QJsonObject describe(const ManagedVm &vm)
{
    const auto &p = vm.profile;
    const auto &s = vm.session;
    QString graphics = QStringLiteral("standard");
    if (p.venusEnabled) {
        graphics = p.venusInstallDisplay ? QStringLiteral("installDisplay") : QStringLiteral("venus");
    } else if (p.vulkanEnabled) {
        graphics = QStringLiteral("vulkan");
    }
    return {
        {QStringLiteral("id"), p.id},
        {QStringLiteral("name"), p.name},
        {QStringLiteral("state"), vm.forceStopping
                                   ? QStringLiteral("Stopping")
                                   : QString::fromLatin1(QMetaEnum::fromType<State>().valueToKey(int(s.state())))},
        {QStringLiteral("actions"), availableActions(vm)},
        {QStringLiteral("console"), s.isControlReady() && s.consolePort() != 0},
        {QStringLiteral("cpuCount"), p.cpuCount},
        {QStringLiteral("memoryMiB"), p.memoryMiB},
        {QStringLiteral("graphics"), graphics},
        {QStringLiteral("error"), s.lastError()},
    };
}

class Agent : public QObject {
public:
    explicit Agent(const QVector<VmProfile> &profiles)
        : m_input(STDIN_FILENO, QSocketNotifier::Read)
    {
        if (!m_output.open(STDOUT_FILENO, QIODevice::WriteOnly | QIODevice::Unbuffered)) {
            qFatal("无法打开工作台代理的输出管道。");
        }
        for (const auto &profile : profiles) {
            auto vm = std::make_unique<ManagedVm>();
            vm->profile = profile;
            auto *entry = vm.get();
            connect(&entry->session, &VmSession::changed, this, [this, entry] {
                publishVm(*entry);
            });
            connect(&entry->session, &VmSession::logAppended, this, [this, entry](const QString &text) {
                logEvent(*entry, text, false);
            });
            m_vms.push_back(std::move(vm));
        }
        connect(&m_input, &QSocketNotifier::activated, this, [this] { readInput(); });
    }

private:
    void write(const QJsonObject &object)
    {
        m_output.write(QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n');
    }

    void publishVm(ManagedVm &vm)
    {
        if (!vm.session.isActive()) vm.forceStopping = false;
        write({{QStringLiteral("event"), QStringLiteral("vm")},
               {QStringLiteral("vm"), describe(vm)}});
    }

    void logEvent(ManagedVm &vm, const QString &text, bool reset)
    {
        write({{QStringLiteral("event"), QStringLiteral("log")},
               {QStringLiteral("vmId"), vm.profile.id},
               {QStringLiteral("seq"), ++vm.logSequence},
               {QStringLiteral("text"), text},
               {QStringLiteral("reset"), reset}});
    }

    void readInput()
    {
        char chunk[4096];
        const auto count = ::read(STDIN_FILENO, chunk, sizeof(chunk));
        if (count < 0 && (errno == EINTR || errno == EAGAIN)) return;
        if (count <= 0) {
            m_input.setEnabled(false);
            QCoreApplication::exit(count < 0 ? 1 : 0);
            return;
        }
        m_buffer.append(chunk, count);
        for (auto newline = m_buffer.indexOf('\n'); newline != -1; newline = m_buffer.indexOf('\n')) {
            if (newline > 4096) {
                QCoreApplication::exit(1);
                return;
            }
            handle(QJsonDocument::fromJson(m_buffer.left(newline)).object());
            m_buffer.remove(0, newline + 1);
        }
        if (m_buffer.size() > 4096) QCoreApplication::exit(1);
    }

    void handle(const QJsonObject &command)
    {
        const auto request = command.value(QStringLiteral("request"));
        const auto reply = [this, request](QJsonValue result) {
            write({{QStringLiteral("request"), request}, {QStringLiteral("result"), result}});
        };
        const auto fail = [this, request](int status, const QString &message) {
            write({{QStringLiteral("request"), request},
                   {QStringLiteral("status"), status}, {QStringLiteral("error"), message}});
        };
        const auto method = command.value(QStringLiteral("method")).toString();
        if (method == QStringLiteral("list")) {
            QJsonArray vms;
            for (const auto &vm : m_vms) vms.append(describe(*vm));
            reply(vms);
            return;
        }

        const auto id = command.value(QStringLiteral("vmId")).toString();
        auto *vm = find(id);
        if (!vm) {
            fail(404, QStringLiteral("找不到虚拟机。"));
        } else if (method == QStringLiteral("log")) {
            reply(QJsonObject{{QStringLiteral("text"), vm->session.log()},
                              {QStringLiteral("seq"), vm->logSequence}});
        } else if (method == QStringLiteral("console")) {
            if (vm->session.isControlReady() && vm->session.consolePort()) {
                reply(vm->session.consolePort());
            } else {
                fail(409, QStringLiteral("虚拟机控制台尚未就绪。"));
            }
        } else if (method == QStringLiteral("action")) {
            const auto action = command.value(QStringLiteral("action")).toString();
            if (action != QStringLiteral("start") && action != QStringLiteral("pause")
                && action != QStringLiteral("resume") && action != QStringLiteral("shutdown")
                && action != QStringLiteral("force-stop")) {
                fail(404, QStringLiteral("找不到电源操作。"));
                return;
            }
            if (!availableActions(*vm).contains(action)) {
                fail(409, QStringLiteral("当前状态无法执行此电源操作。"));
                return;
            }
            if (action == QStringLiteral("start")) {
                logEvent(*vm, {}, true);
                vm->session.start(vm->profile);
            } else if (action == QStringLiteral("shutdown")) {
                vm->session.shutdown();
            } else if (action == QStringLiteral("force-stop")) {
                vm->forceStopping = true;
                publishVm(*vm);
                vm->session.forceStop();
            } else {
                vm->session.setPaused(action == QStringLiteral("pause"));
            }
            reply(QJsonObject{{QStringLiteral("accepted"), true}});
        } else {
            fail(404, QStringLiteral("找不到代理操作。"));
        }
    }

    ManagedVm *find(const QString &id) const
    {
        for (const auto &vm : m_vms) {
            if (vm->profile.id == id) return vm.get();
        }
        return nullptr;
    }

    QSocketNotifier m_input;
    QFile m_output;
    QByteArray m_buffer;
    std::vector<std::unique_ptr<ManagedVm>> m_vms;
};
} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("qemu-workbench-agent"));
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Web 工作台的本地 QEMU 会话代理"));
    parser.addHelpOption();
    const QCommandLineOption library(QStringLiteral("library"), QStringLiteral("现有虚拟机配置库"), QStringLiteral("文件"));
    parser.addOption(library);
    parser.process(app);

    const auto path = parser.value(library);
    if (!QFileInfo(path).isFile()) {
        qCritical("请通过 --library 提供现有的虚拟机配置库。");
        return 2;
    }
    QString error;
    const auto profiles = VmProfileStore(path).load(&error);
    if (!error.isEmpty()) {
        qCritical().noquote() << error;
        return 2;
    }
    Agent agent(profiles);
    return app.exec();
}
