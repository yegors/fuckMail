// MailBackend's core: the engine connection and request queue, account
// selection, the mail list with its sections and caches, the reader, mail
// actions, draft saving, calendar windows, saved views and shutdown.
#include "MailBackend.h"
#include "ReplyDocument.h"
#include "ReceivedBody.h"
#include <QClipboard>
#include <QGuiApplication>
#include <QFontDatabase>
#include <QFutureWatcher>
#include <QPromise>
#include <algorithm>
#include <iterator>
#include <memory>
#include "IpcTrust.h"
#include "CalendarLayout.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDebug>
#include <QDesktopServices>
#include <QFileInfo>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QScopedValueRollback>
#include <QUrl>
#include <QUuid>
#include <QTimeZone>

namespace {
constexpr qsizetype maxFrame = 1024 * 1024;
QString uuid() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }
bool quietDiagnosticRead(const QString &method) {
    return method == "status" || method == "google_sync_status" || method == "google_auth_status"
        || method == "assist_job" || method == "assist_status" || method == "assist_progress" || method == "mail_notifications" || method == "calendar_reminders";
}
// A message source can carry up to ~1 MB of raw text that only the source
// dialog shows. Readers and their caches keep the rest.
QJsonObject withoutRaw(QJsonObject source) { source.remove(QStringLiteral("raw")); return source; }
// Inbox sections in list order: To review, Delayed, Today, This Week, This Month,
// then older months newest first and undated last.
QString sectionOrder(const QString &key) {
    if (key == u"review") return QStringLiteral("0");
    if (key == u"held") return QStringLiteral("1");
    if (key == u"done:today") return QStringLiteral("200000000");
    if (key == u"done:week") return QStringLiteral("200000001");
    if (key == u"done:month") return QStringLiteral("200000002");
    static const QRegularExpression month(QStringLiteral(R"(^done:(\d{4})-(\d{2})$)"));
    const auto match = month.match(key);
    if (!match.hasMatch()) return QStringLiteral("3");
    return u'2' + QString::number(99999999 - (match.captured(1).toInt() * 12 + match.captured(2).toInt())).rightJustified(8, u'0');
}
// The counts and coverage a conversations reply gives for its whole view.
QVariantMap listSummary(const QJsonObject &result) {
    return {{"filtered_conversation_count", result["filtered_conversation_count"].toVariant()},
        {"filtered_group_counts", result["filtered_group_counts"].toVariant()},
        {"done_months", result["done_months"].toVariant()},
        {"expanded_conversation_count", result["expanded_conversation_count"].toVariant()},
        {"account_counts", result["account_counts"].toVariant()}, {"coverage", result["coverage"].toVariant()}};
}
// Whether a list row carries one of `labels`, the ids of a label choice.
bool rowLabelled(const QVariantMap &row, const QStringList &labels) {
    for (const auto &value : row.value("categories").toList())
        if (labels.contains(value.toMap().value("id").toString())) return true;
    return false;
}

}

MailBackend::MailBackend(QString profile, QString engine, QObject *parent, bool fixtureClock, bool liveProfile)
    : QObject(parent), m_accountModel(this), m_allAccountModel(this), m_conversationModel(this), m_messageModel(this), m_profile(std::move(profile)), m_engine(std::move(engine)), m_fixtureClock(fixtureClock), m_liveProfileRequested(liveProfile), m_syntheticProfile(!liveProfile) {
    initializeCalendarSearch();
    initializeSendUndo();
    m_readerPool.setMaxThreadCount(1);
    // Only a return counts: the first activation at launch already starts sync.
    connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (state != Qt::ApplicationActive) { m_leftApplication = m_seenActive; return; }
        m_seenActive = true;
        if (std::exchange(m_leftApplication, false)) applicationActivated();
    });
    connect(this, &MailBackend::accountsChanged, this, [this] { m_allAccountModel.replace(QStringLiteral("account-settings"), m_allAccounts); });
    m_readerPrefetchTimer.setSingleShot(true); m_readerPrefetchTimer.setInterval(60);
    // Just past the list's 170 ms collapse; then the row takes its new place.
    m_leavingTimer.setSingleShot(true); m_leavingTimer.setInterval(190);
    connect(&m_leavingTimer, &QTimer::timeout, this, [this] {
        const auto leaving = m_leavingRow.value("id").toString();
        m_leavingRow.clear(); m_leavingIndex = -1;
        // The folded row takes its new place now, from what is known here, so
        // both sections show their final state at once (the last one in To
        // review leaves "Inbox zero"); the refresh then reconciles the list
        // with Core. Filed mail, and a row this view no longer holds, just go.
        auto rows = m_conversations;
        bool changed = false;
        const auto done = doneSections();
        for (auto value = rows.begin(); value != rows.end();) {
            auto row = value->toMap();
            if (!row.value("leaving").toBool() || row.value("id").toString() != leaving) { ++value; continue; }
            changed = true;
            if (row.value("leave_kind").toString() == u"filed" || row.value("uncounted").toBool() || flagGroup(row).isEmpty()) {
                // Core's counts hold a filed row until its list says it left.
                const auto counted = countedSection(row, done);
                if (!counted.isEmpty() && m_localMail.contains(m_account + u'\n' + leaving)) --m_sectionAdjust[counted];
                value = rows.erase(value); continue;
            }
            for (const auto *key : {"leaving", "leave_kind", "pinned", "pinned_from", "display_group", "counted_section"}) row.remove(QLatin1String(key));
            // Core's list may already count it in its new group.
            if (const auto from = value->toMap().value("pinned_from").toString(); !from.isEmpty()) row["group"] = from;
            row["local_flags"] = true;
            *value = row; ++value;
        }
        if (changed && publishConversations(std::move(rows))) emit conversationsChanged();
        // A change still saving refreshes the list when it is confirmed.
        if (m_connected && !m_shutdown && !m_mutatingConversation) loadConversations(false, true);
    });
    m_reviewLeaveTimer.setSingleShot(true);
    connect(&m_reviewLeaveTimer, &QTimer::timeout, this, &MailBackend::leaveReview);
    connect(&m_readerPrefetchTimer, &QTimer::timeout, this, [this] {
        const auto id = m_readerPrefetchTarget, account = m_account;
        const auto generation = m_generation;
        const auto lifecycle = lifecycleAccount(account).value("lifecycle").toMap().value("revision").toLongLong();
        if (!m_connected || m_shutdown || id.isEmpty() || id == m_selected) return;
        requestReader(account, {{"id", id}}, [this, id, account, generation, lifecycle](auto result, bool ok) {
            if (generation != m_generation || account != m_account || id != m_readerPrefetchTarget) return;
            if (!ok) { m_readerPrefetchTarget.clear(); return; }
            prepareReader(account, id, result.toVariantMap(), generation, lifecycle, true,
                [this, id, account, lifecycle](auto data) { cacheConversation(account, id, data, lifecycle); });
        }, "conversation", true);
    });
    connect(this, &MailBackend::accountChanged, this, [this] { loadOutgoing(); });
    // The current-account view filters what was read for every account.
    connect(this, &MailBackend::accountChanged, this, [this] {
        if (m_preferences.value("calendar_account_visibility").toString() == "current") { emit eventsChanged(); emit timelineChanged(); }
    });
    connect(this, &MailBackend::todayChanged, this, &MailBackend::followToday);
    connect(this, &MailBackend::conversationChanged, this, [this] {
        const auto scope = QJsonDocument(QJsonArray{m_account, m_selected}).toJson(QJsonDocument::Compact);
        if (!m_messageModel.replace(QString::fromUtf8(scope), conversation().value("messages").toList())) {
            m_messageModel.replace({}, {});
            fail("The message reader received an invalid identity. Refresh to continue.");
        }
    });
    m_notificationTimer.setInterval(15000);
    connect(&m_notificationTimer, &QTimer::timeout, this, &MailBackend::pollNotifications);
    for (auto signal : {&MailBackend::preferencesChanged, &MailBackend::connectedChanged, &MailBackend::startupReadyChanged,
            &MailBackend::accountsChanged, &MailBackend::calendarSourcesChanged})
        connect(this, signal, this, &MailBackend::configureNotifications);
    connect(this, &MailBackend::draftChanged, this, [this] {
        if (!m_googleSendPending.isEmpty() && m_googleSendPending["authored"].toObject() != googleSendAuthorSnapshot())
            cancelPendingGoogleSend("The draft changed before sending. Review it and press Send again.");
    });
    m_sendProgressTimer.setInterval(150);
    connect(&m_sendProgressTimer, &QTimer::timeout, this, &MailBackend::pollSendProgress);
    m_googleSendWaitTimer.setInterval(1000);
    connect(&m_googleSendWaitTimer, &QTimer::timeout, this, [this] {
        if (m_googleSendPending.isEmpty() || !m_googleSendPending.contains("waiting_since")) { m_googleSendWaitTimer.stop(); return; }
        if (!m_savingDraft && !m_draftDirty) finishGoogleSendSave(true);
        if (!m_googleSendPending.isEmpty()) loadActiveDraft();
    });
    connect(this, &MailBackend::googleSyncChanged, this, &MailBackend::draftChanged);
    m_calendarDate = todayDate(); m_timelineDate = todayDate();
    m_clockTimer.setSingleShot(true);
    connect(&m_clockTimer, &QTimer::timeout, this, &MailBackend::tickClock);
    // A changed display zone or profile kind can move today and the current minute.
    connect(this, &MailBackend::preferencesChanged, this, &MailBackend::tickClock);
    connect(this, &MailBackend::connectedChanged, this, &MailBackend::tickClock);
    tickClock();
    m_calendarPrefetchTimer.setSingleShot(true); m_calendarPrefetchTimer.setInterval(250);
    connect(&m_calendarPrefetchTimer, &QTimer::timeout, this, &MailBackend::prefetchCalendarWindows);
    m_calendarScrollTimer.setSingleShot(true); m_calendarScrollTimer.setInterval(150);
    connect(&m_calendarScrollTimer, &QTimer::timeout, this, [this] {
        if (!m_calendarReady) requestVisibleCalendar();
        refreshCalendarMailActivity();
    });
    m_navigationSaveTimer.setSingleShot(true); m_navigationSaveTimer.setInterval(800);
    connect(&m_navigationSaveTimer, &QTimer::timeout, this, &MailBackend::savePreferences);
    m_socket.setReadBufferSize(maxFrame + 1);
    m_connectTimer.setInterval(150);
    connect(&m_connectTimer, &QTimer::timeout, this, &MailBackend::attemptConnection);
    connect(&m_socket, &QLocalSocket::readyRead, this, &MailBackend::receive);
    connect(&m_socket, &QLocalSocket::connected, this, [this] {
        QString trustError;
        if (!verifyEnginePeer(m_socket.socketDescriptor(), m_enginePid, trustError)) {
            // A new engine may have replaced a killed one since its discovery
            // was read. It removes the old file before it listens, so the file
            // then differs and the connect timer checks the new one in full.
            // An unchanged file means an unexpected process, which is final.
            QString changed;
            const auto now = readPrivateDiscovery(m_profile, changed);
            if (now["pid"].toInteger() != m_enginePid || now["token"].toString() != m_token) { m_socket.abort(); return; }
            m_connectTimer.stop(); fail(trustError); m_socket.abort(); return;
        }
        request("hello", {}, {{"token", m_token}, {"client", "gui"}}, [this](auto result, bool ok) {
            if (!ok) {
                // A rejected response already supplied a fatal error. A socket
                // disappearing before hello can be a writer still shutting down.
                if (!m_error.isEmpty()) m_connectTimer.stop();
                m_socket.abort(); return;
            }
            const bool synthetic = result["mode"] != "live";
            if ((m_liveProfileRequested && synthetic) || (!synthetic && m_fixtureClock)) {
                m_connectTimer.stop(); fail("The selected profile does not match the requested live or fixture mode."); m_socket.abort(); return;
            }
            m_syntheticProfile = synthetic;
            m_connectTimer.stop();
            m_connected = true; m_error.clear(); m_closeUnsaved = false;
            m_calendarRevision = -1; m_mailRevision = -1;
            m_uiGenerations = {};
            emit connectedChanged(); emit errorChanged();
            loadPreferences(); loadCalendarSources();
            if (m_account.isEmpty()) loadAccounts();
            else refresh();
            m_pollTimer.start();
            if (!m_viewDirty.isEmpty()) m_viewTimer.start();
            // A profile whose list never comes (no mail, a failed read) still syncs.
            QTimer::singleShot(3000, this, &MailBackend::localMailShown);
        });
    });
    connect(&m_socket, &QLocalSocket::disconnected, this, [this] {
        const auto wasConnected = m_connected;
        m_connected = false; m_pollTimer.stop(); emit connectedChanged();
        cancelQueuedSends("Pending sends cancelled after disconnection. Drafts are saved.");
        cancelQueuedCalendarDeletions();
        m_mailViewCache.clear(); m_readerCache.clear();
        cancelGoogleOperations();
        // Sync this window ran starts again on the engine that reconnects.
        if (wasConnected && !m_shutdown)
            for (auto it = m_googleSync.cbegin(); it != m_googleSync.cend(); ++it)
                if (it.value().toMap().value("owned").toBool()) m_startupGoogleAccounts.insert(it.key());
        m_googleSync.clear(); m_googleSyncLimits.clear(); emit googleSyncChanged();
        m_googleAuthAttempt.clear();
        if (m_googleAuthBusy) setGoogleAuth({{"phase", "cancelled"}});
        m_outgoing.clear(); m_inFlight.clear(); m_buffer.clear(); m_queuedMailActions.clear();
        for (const auto &read : std::exchange(m_heldReads, {})) m_localMail.remove(read.account + u'\n' + read.id);
        auto pending = std::move(m_pending); m_pending.clear();
        for (auto &item : pending) item.callback({}, false);
        if (m_shutdown) finishShutdown();
        else if ((wasConnected || !m_connectTimer.isActive()) && m_error.isEmpty())
            fail("The local engine disconnected. Your unsaved reply remains here. Reconnect to continue.");
        // Mail is local, so a dropped engine is started again without a click.
        // After three drops in five minutes the error stays, with Reconnect.
        if (wasConnected && !m_shutdown && m_startupClock.isValid()) {
            if (!m_autoReconnectWindow.isValid() || m_autoReconnectWindow.elapsed() > 300000) { m_autoReconnectWindow.start(); m_autoReconnects = 0; }
            if (m_autoReconnects++ < 3)
                QTimer::singleShot(1000, this, [this] {
                    if (!m_connected && !m_shutdown && m_socket.state() == QLocalSocket::UnconnectedState) start();
                });
        }
    });
    connect(&m_socket, &QLocalSocket::errorOccurred, this, [this](auto) {
        if (m_connected) fail(m_socket.errorString());
    });
    m_pollTimer.setInterval(1000);
    connect(&m_pollTimer, &QTimer::timeout, this, [this] {
        const auto now = QDateTime::currentMSecsSinceEpoch();
        const auto keys = m_pending.keys();
        for (const auto &id : keys) {
            // Starting sync can wait on a keychain prompt the user has not
            // answered yet; that is not the engine failing.
            const auto &pending = m_pending[id];
            // A busy store can hold a request for many seconds while the engine
            // is alive; giving up on it then would stop the engine.
            const qint64 limit = pending.method == "google_sync_start" || pending.method == "google_sync_refresh" ? 120000 : 60000;
            if (pending.started > 0 && now - pending.started > limit) {
                fail("The local engine did not answer in time. Reconnect to continue.");
                m_socket.abort(); return;
            }
        }
        if (m_pending.size() > 12 || m_shutdown) return;
        if (!m_syntheticProfile && (!m_queryActivity.isValid() || m_queryActivity.elapsed() >= 500)) { pollGoogleSync(); pollMailDelivery(); }
        request("status", {}, {}, [this](auto result, bool ok) {
            if (ok) refreshFromStatus(result);
        });
    });
    // Coalesce an input burst without spending most of the paint budget waiting.
    // Superseded queued queries are discarded by sendNext().
    m_searchTimer.setSingleShot(true); m_searchTimer.setInterval(25);
    m_searchTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_searchTimer, &QTimer::timeout, this, [this] { loadRescoped(m_queryShown); });
    m_draftTimer.setSingleShot(true); m_draftTimer.setInterval(450);
    connect(&m_draftTimer, &QTimer::timeout, this, &MailBackend::saveDraft);
    // Draft chips follow saves, account changes and synced Gmail drafts.
    m_draftChipsTimer.setSingleShot(true); m_draftChipsTimer.setInterval(600);
    connect(&m_draftChipsTimer, &QTimer::timeout, this, &MailBackend::refreshDraftChips);
    for (auto signal : {&MailBackend::draftChanged, &MailBackend::accountChanged, &MailBackend::accountsChanged, &MailBackend::connectedChanged})
        connect(this, signal, &m_draftChipsTimer, qOverload<>(&QTimer::start));
    // The server is searched once typing pauses, not per keystroke.
    m_remoteSearchTimer.setSingleShot(true); m_remoteSearchTimer.setInterval(600);
    connect(&m_remoteSearchTimer, &QTimer::timeout, this, &MailBackend::runRemoteSearch);
    connect(this, &MailBackend::queryChanged, this, &MailBackend::scheduleRemoteSearch);
    connect(this, &MailBackend::accountChanged, this, &MailBackend::scheduleRemoteSearch);
    m_viewTimer.setSingleShot(true); m_viewTimer.setInterval(700);
    connect(&m_viewTimer, &QTimer::timeout, this, [this] {
        for (const auto &account : m_viewDirty.values()) saveView(account);
    });
}

MailBackend::~MailBackend() {
    cancelGoogleOperations(false);
    // A fatal GUI exit may destroy a still-connected backend. Detach callbacks
    // before member destruction: QLocalSocket::~QLocalSocket can emit signals
    // after the pending-request maps and buffers have already been destroyed.
    for (auto timer : {&m_clockTimer, &m_connectTimer, &m_pollTimer, &m_searchTimer, &m_draftTimer, &m_viewTimer, &m_notificationTimer, &m_actionTimer, &m_calendarMailActivityTimer, &m_calendarPrefetchTimer, &m_calendarScrollTimer, &m_navigationSaveTimer, &m_remoteSearchTimer, &m_googleSendWaitTimer}) {
        timer->stop(); QObject::disconnect(timer, nullptr, this, nullptr);
    }
    QObject::disconnect(&m_socket, nullptr, this, nullptr);
    m_socket.abort();
}

void MailBackend::start() {
    if (m_connected || m_socket.state() == QLocalSocket::ConnectingState) return;
    clearError(); cancelShutdown(); m_shutdownEmitted = false; m_buffer.clear(); m_startupClock.start();
    m_launchAttempts = 0; m_launchDelay = 1000; m_nextLaunch = 0; m_launchedPids.clear();
    m_connectTimer.start(); attemptConnection();
}

QString MailBackend::profilePath() const { return QDir::toNativeSeparators(m_profile); }
void MailBackend::revealProfile() { QDesktopServices::openUrl(QUrl::fromLocalFile(m_profile)); }

void MailBackend::attemptConnection() {
    // An engine that is closing keeps the profile until it has finished, so
    // a new one is started for up to two minutes.
    if (m_startupClock.elapsed() >= 120000) {
        m_connectTimer.stop(); m_socket.abort(); fail("Cannot start the local engine. Check that fm-engine is installed beside the app, then reconnect."); return;
    }
    if (m_socket.state() != QLocalSocket::UnconnectedState) return;
    // An engine that refused this profile will refuse it again; say why now.
    if (const auto refusal = readStartupRefusal(m_profile, m_launchedPids); !refusal.isEmpty()) {
        m_connectTimer.stop(); fail(refusal); return;
    }
    QString trustError;
    const auto info = readPrivateDiscovery(m_profile, trustError);
    if (!trustError.isEmpty()) { m_connectTimer.stop(); fail(trustError); return; }
    if (!info.isEmpty()) {
        m_token = info["token"].toString();
        m_enginePid = info["pid"].toInteger();
        auto endpoint = info["endpoint"].toString();
        if (info["protocol"].toInt() != 1 || endpoint.isEmpty() || m_token.isEmpty()) {
            m_connectTimer.stop(); fail("The local engine discovery is incompatible. Install matching GUI and engine binaries."); return;
        }
        {
#ifdef Q_OS_WIN
            if (endpoint.startsWith("\\\\.\\pipe\\")) endpoint = endpoint.mid(9);
#endif
            m_socket.connectToServer(endpoint);
        }
    }
    if (m_launchAttempts < 40 && m_startupClock.elapsed() >= m_nextLaunch) {
        // Detached children keep their independent CLI-owned lifetime. Startup
        // retries are bounded; discovery can disappear before the old lock closes.
        ++m_launchAttempts;
        m_nextLaunch = m_startupClock.elapsed() + m_launchDelay;
        m_launchDelay = qMin(m_launchDelay * 2, 4000);
        QProcess process;
        process.setProgram(m_engine); process.setArguments({"--profile", m_profile});
        if (property("demoProfileRequested").toBool()) process.setArguments({"--profile", m_profile, "--demo-profile"});
        if (m_liveProfileRequested) process.setArguments({"--profile", m_profile, "--live-profile"});
        if (m_launchAttempts == 1 && property("verificationFixture").toString() == "snapshot")
            process.setArguments({"--profile", m_profile, "--verification-fixture", "snapshot"});
        process.setStandardOutputFile(QProcess::nullDevice());
        process.setStandardErrorFile(QProcess::nullDevice());
        qint64 pid = 0;
        if (!process.startDetached(&pid)) {
            m_connectTimer.stop(); fail("Could not launch fm-engine. Use --engine to select its executable.");
        }
        else {
            m_launchedPids.append(pid);
            if (qEnvironmentVariableIsSet("FM_GUI_TEST_TRACE"))
                qInfo() << "GUI engine launch attempt" << m_launchAttempts;
        }
    }
}

void MailBackend::request(const QString &method, const QString &account, const QJsonObject &params, Callback callback, bool retainOnNavigation) {
    if (blockArchivedRequest(method, account)) {
        callback({{"code", "account_removed"}, {"message", "This account is a read-only archive. Restore it explicitly before making changes."}}, false); return;
    }
    const bool automaticRead = method == "status" || method == "message_source" || method == "message_invite" || method == "attached_message" || method == "assist_progress" || method == "google_send_progress" || (m_automaticReadScope && (method == "accounts" || method == "preferences_get"
        || method == "categories" || method == "conversation" || method == "draft_get" || method == "capture_history"
        || method == "google_sync_status" || method == "google_mail_mutation_status" || method == "conversations" || method == "google_sent" || method == "google_sent_message"
        || method == "calendar_combined" || method == "calendar_sources"));
    // Synchronous cancellation/error callbacks can issue user work. The caller's
    // polling origin applies only to this read, never to a reentrant request.
    QScopedValueRollback<bool> origin(m_automaticReadScope, false);
    if (method == "conversations" || method == "conversation" || method == "drafts" || method == "sender_summary") pruneSupersededQueries();
    if (m_socket.state() != QLocalSocket::ConnectedState || m_pending.size() >= 32) {
        emit debugEvent("WARN", "IPC", "Request not admitted", {{"method", method}, {"code", m_pending.size() >= 32 ? "queue_full" : "disconnected"}});
        callback({}, false); return;
    }
    QString id = QString::number(++m_sequence);
    QJsonObject envelope{{"version", 1}, {"id", id}, {"method", method}, {"params", params}};
    if (!account.isEmpty()) envelope["account"] = account;
    const auto wire = QJsonDocument(envelope).toJson(QJsonDocument::Compact) + '\n';
    if (wire.size() > maxFrame) { fail("This request is too large for the current local interface."); callback({}, false); return; }
    const bool searchText = (method == "conversations" || method == "drafts") && !params.contains("cursor") && params["offset"].toInt() == 0
        && !params["query"].toString().trimmed().isEmpty();
    m_pending.insert(id, {std::move(callback), 0, method, account, m_generation, m_listGeneration, m_quietCalendarRead ? -1 : m_calendarGeneration, m_senderCardGeneration, automaticRead, 0, searchText, retainOnNavigation});
    m_outgoing.enqueue({id, wire});
    sendNext();
}
void MailBackend::pruneSupersededQueries() {
    QQueue<QPair<QString, QByteArray>> retained;
    QList<Callback> cancelled;
    for (auto &next : m_outgoing) {
        auto pending = m_pending.find(next.first);
        if (pending == m_pending.end()) continue;
        if (pending->retainOnNavigation) { retained.enqueue(std::move(next)); continue; }
        if (((pending->method == "conversations" || pending->method == "drafts")
            && (pending->account != m_account || pending->listGeneration != m_listGeneration))
            || ((pending->method == "conversation" || pending->method == "message_source" || pending->method == "draft_get") && (pending->account != m_account || pending->generation != m_generation))
            || (pending->method == "sender_summary" && (pending->account != m_account || pending->senderGeneration != m_senderCardGeneration))) {
            // These requests have not reached the engine. Their callbacks also
            // check generation/account, so cancellation cannot replace current
            // rows or mark a superseded reader load reviewed. All durable
            // writes retain their ordering barriers.
            cancelled.append(std::move(pending->callback));
            m_pending.erase(pending);
        } else retained.enqueue(std::move(next));
    }
    m_outgoing.swap(retained);
    for (auto &callback : cancelled) callback({}, false);
}
void MailBackend::sendNext() {
    if (!m_inFlight.isEmpty() || m_socket.state() != QLocalSocket::ConnectedState) return;
    pruneSupersededQueries();
    while (!m_outgoing.isEmpty()) {
        qsizetype selected = 0;
        // An explicit query, address suggestions or a mail change pass an
        // unsent prefix of automatic reads, so marking mail read or Done, or
        // typing an address, never waits behind polling. Any other manual read or write is an ordering barrier.
        // After four bypasses a polling read runs first, so sustained use
        // cannot starve refresh.
        for (qsizetype index = 0; index < m_outgoing.size(); ++index) {
            const auto pending = m_pending.constFind(m_outgoing[index].first);
            if (pending == m_pending.cend()) break;
            if (pending->automaticRead && pending->queryBypasses < 4) continue;
            if (!pending->automaticRead && (pending->method == "conversations"
                || pending->method == "conversation" || pending->method == "view_get"
                || pending->method == "drafts" || pending->method == "sender_summary"
                || pending->method == "recipient_suggestions"
                || isMailAction(pending->method) || pending->method == "mail_undo")) selected = index;
            break;
        }
        for (qsizetype index = 0; index < selected; ++index) ++m_pending[m_outgoing[index].first].queryBypasses;
        auto next = m_outgoing.takeAt(selected);
        auto pending = m_pending.find(next.first);
        if (pending == m_pending.end()) continue;
        m_inFlight = next.first;
        pending->started = QDateTime::currentMSecsSinceEpoch();
        if (!pending->automaticRead && !quietDiagnosticRead(pending->method))
            emit debugEvent("DEBUG", "IPC", "Request dispatched", {{"method", pending->method}, {"request_ref", next.first}, {"queued", m_outgoing.size()}});
        m_socket.write(next.second);
        return;
    }
}

void MailBackend::receive() {
    m_buffer += m_socket.readAll();
    if (m_buffer.size() > maxFrame && !m_buffer.contains('\n')) {
        fail("The local engine sent an oversized response."); m_socket.abort(); return;
    }
    while (m_buffer.contains('\n')) {
        const auto end = m_buffer.indexOf('\n');
        if (end > maxFrame) { fail("The local engine sent an oversized response."); m_socket.abort(); return; }
        const auto line = m_buffer.left(end); m_buffer.remove(0, end + 1);
        QJsonParseError error;
        const auto response = QJsonDocument::fromJson(line, &error).object();
        if (error.error != QJsonParseError::NoError || response["version"].toInt() != 1) {
            fail("The local engine returned an incompatible response."); m_socket.abort(); return;
        }
        const QString id = response["id"].toString();
        if (!m_pending.contains(id)) continue;
        if (id != m_inFlight) { fail("The local engine returned a response out of order."); m_socket.abort(); return; }
        auto pending = m_pending.take(id); m_inFlight.clear();
        const bool ok = response["ok"].toBool();
        const auto debugError = response["error"].toObject();
        QVariantMap debugFields{{"method", pending.method}, {"request_ref", id}, {"elapsed_ms", QDateTime::currentMSecsSinceEpoch() - pending.started}};
        if (!ok) {
            debugFields["code"] = debugError["code"].toString();
            const auto retry = debugError["details"].toObject().value("retry_after_secs");
            if (retry.isDouble()) debugFields["retry_after_secs"] = retry.toInteger();
        }
        if (!ok || (!pending.automaticRead && !quietDiagnosticRead(pending.method)) || debugFields["elapsed_ms"].toLongLong() >= 1000)
            emit debugEvent(ok ? "DEBUG" : "ERROR", "IPC", ok ? "Request completed" : debugError["message"].toString("Request failed"), debugFields);
        bool currentRead = true;
        if (pending.method == "conversations" || pending.method == "drafts") currentRead = pending.account == m_account && pending.listGeneration == m_listGeneration;
        else if (pending.method == "conversation" || pending.method == "draft_get") currentRead = pending.account == m_account && pending.generation == m_generation;
        else if (pending.method == "categories" || pending.method == "capture_history" || pending.method == "view_get") currentRead = pending.account == m_account;
        else if (pending.method == "calendar_combined") currentRead = pending.calendarGeneration == m_calendarGeneration;
        else if (pending.method == "sender_summary") currentRead = pending.account == m_account && pending.senderGeneration == m_senderCardGeneration;
        const auto errorCode = response["error"].toObject()["code"].toString();
        const bool retryCursor = pending.method == "conversations" && errorCode == "stale_cursor";
        const bool searchRefusal = pending.searchText && errorCode == "invalid_request";
        // saveView merges and retries a view another interface saved first, and
        // drops a saved reference whose message or thread is gone.
        const bool viewMerge = pending.method == "view_save" && (errorCode == "stale_revision"
            || (errorCode == "not_found" && response["error"].toObject()["details"].toObject()["view_key"].isString()));
        // requestMailAction retries or reports a refused mail action itself.
        const bool mailRetry = isMailAction(pending.method) && errorCode == "stale_revision";
        if (!ok && qEnvironmentVariableIsSet("FM_GUI_TEST_TRACE")) qInfo() << "GUI request failed:" << pending.method << errorCode;
        if (!ok && currentRead && !retryCursor && !searchRefusal && !viewMerge && !mailRetry) fail(response["error"].toObject()["message"].toString("The operation failed."));
        pending.callback(ok ? response["result"].toObject() : response["error"].toObject(), ok);
        sendNext();
    }
}

void MailBackend::fail(const QString &message) { m_error = message; emit errorChanged(); }
void MailBackend::clearError() { m_error.clear(); emit errorChanged(); }
QVariantMap MailBackend::currentAccount() const {
    return lifecycleAccount(m_account);
}

void MailBackend::loadAccounts() {
    request("accounts", {}, {{"include_removed", true}}, [this](auto result, bool ok) {
        if (!ok) return;
        if (!m_initialAccountsLoaded) {
            for (const auto &entry : result["accounts"].toArray()) {
                const auto row = entry.toObject(), google = row["google"].toObject();
                if (row["lifecycle"].toObject()["state"] != "removed" && google["connection_state"] == "connected"
                    && google["sync"].toObject()["state"].isString() && google["sync"].toObject()["state"] != "not_started")
                    m_startupGoogleAccounts.insert(row["id"].toString());
            }
            m_initialAccountsLoaded = true; emit startupReadyChanged();
        }
        const auto all = result["accounts"].toArray().toVariantList();
        const bool changed = all != m_allAccounts;
        bool lifecycleChanged = false;
        for (const auto &entry : all) {
            const auto row = entry.toMap(), previous = lifecycleAccount(row.value("id").toString());
            if (!previous.isEmpty() && row.value("lifecycle") != previous.value("lifecycle")) lifecycleChanged = true;
        }
        m_allAccounts = all;
        QVariantList accounts;
        for (const auto &entry : all)
            if (entry.toMap().value("lifecycle").toMap().value("state").toString() != "removed") accounts.append(entry);
        if (accounts != m_accounts) {
            if (!publishAccounts(accounts)) return;
        }
        if (changed) { emit accountsChanged(); emit currentAccountChanged(); reconcileAccountLifecycle(); }
        if (lifecycleChanged) { loadCalendarSources(); loadCalendar(); }
        resumeStartupGoogleSync();
        if (m_account.isEmpty() && !m_accounts.isEmpty()) selectAccount(m_accounts.first().toMap()["id"].toString());
    });
}

bool MailBackend::publishAccounts(QVariantList accounts) {
    m_accounts = std::move(accounts);
    if (m_accountModel.replace(QStringLiteral("account-inventory"), m_accounts)) return true;
    m_accounts.clear();
    m_accountModel.replace(QStringLiteral("account-inventory"), {});
    emit accountsChanged(); emit currentAccountChanged();
    fail("The local engine returned missing or duplicate account identities.");
    return false;
}

// Inbox sections: review, held, Today, This Week, This Month and one per older Done
// month. The first five fold when collapsed; older months start folded and
// open when chosen. Both lists are kept in the account's saved view.
static bool fixedSection(const QString &section) {
    return section == u"review" || section == u"held" || section == u"done:today" || section == u"done:week" || section == u"done:month";
}
static bool olderSection(const QString &section) {
    if (section == u"done:undated") return true;
    return section.startsWith(u"done:") && section.size() == 12
        && QDate::fromString(section.mid(5) + u"-01", Qt::ISODate).isValid();
}
static bool validSection(const QString &section) { return fixedSection(section) || olderSection(section); }
static const QStringList weekdays{"monday", "tuesday", "wednesday", "thursday", "friday", "saturday", "sunday"};
void MailBackend::selectAccount(const QString &id) {
    ++m_accountSelectionRequests;
    m_lastAccountSelectionRequest = id;
    m_lastAccountSelectionDirty = m_draftDirty;
    m_lastAccountSelectionBusy = draftBusy();
    if (id == m_account) return;
    if (m_draftTransferDestination["account"].toString() != id) m_draftTransferDestination = {};
    if (m_unsavedAccountBuffer) { m_afterAccountDisposition = [this, id] { selectAccount(id); }; accountNavigationAllowed(); return; }
    if (id.isEmpty() || lifecycleAccount(id).isEmpty() || (accountRemoved(id) && m_archiveSelection != id)) return;
    cancelPendingGoogleSend("Send cancelled by mailbox navigation. Press Send again after reviewing the draft.");
    if (m_draftDirty || draftBusy()) { m_afterDraftSave = [this, id] { selectAccount(id); }; saveDraft(); return; }
    clearSenderCard();
    m_queryActivity.start();
    if (!m_account.isEmpty()) saveView(m_account);
    m_afterConversationMutation = {}; m_captureNextOffset = -1;
    m_collapsedGroups.clear(); m_openSections.clear();
    m_searchFolds = false; m_savedCollapsedGroups.clear(); m_savedOpenSections.clear();
    ++m_generation; const int generation = m_generation;
    m_accountViewRestorationGeneration = generation;
    ++m_draftSaveGeneration;
    if (!accountRemoved(id)) m_archiveSelection.clear();
    if (!m_attachmentQueues.value(attachmentImportKey()).isEmpty()) m_attachmentQueuePaused.insert(attachmentImportKey());
    dropEmptyNewDraft();
    m_account = id; m_conversation.clear(); m_draft.clear(); m_activeDraft.clear(); m_recipientInputs.clear(); m_selected.clear(); m_draftStatus.clear(); m_pinnedRow.clear(); m_pinnedIndex = -1;
    m_query.clear(); m_category.clear(); m_filters.clear(); m_querySummary.clear(); m_sectionAdjust.clear(); m_captureStatus.clear(); m_folder = "inbox"; m_categories.clear(); m_captures.clear(); m_nextOffset = -1; m_nextCursor.clear(); m_loading = false;
    // Until its own list arrives, an account without cached rows is loading,
    // never empty: its view is read first, then its list.
    m_searchTerms.clear(); m_searchError.clear(); m_searchPeople.clear(); m_searchPeopleQuery.clear(); ++m_searchPeopleGeneration;
    emit searchTermsChanged(); emit searchPeopleChanged(); emit recentSearchesChanged();
    // Restore only observed mail projections. The fresh view/source requests
    // below still own current state and every read-on-open mutation.
    // Publish the destination once. Clearing first destroys every delegate
    // before immediately replacing it with the already validated cached view.
    if (!restoreMailView()) { publishConversations({}); m_loading = true; }
    emit loadingChanged();
    emit accountChanged(); emit currentAccountChanged(); emit accountLifecycleChanged(); emit categoriesChanged(); emit queryChanged(); emit conversationChanged(); emit draftChanged(); emit conversationsChanged(); emit capturesChanged(); emit mailDeliveryChanged();
    request("view_get", id, {}, [this, id, generation, listGeneration = m_listGeneration](auto result, bool ok) {
        if (m_accountViewRestorationGeneration == generation) m_accountViewRestorationGeneration = -1;
        if (ok) {
            auto latest = result["view"].toObject().toVariantMap();
            const auto pending = m_viewPending.value(id);
            for (auto it = pending.cbegin(); it != pending.cend(); ++it) latest[it.key()] = it.value();
            m_views[id] = latest; m_viewRevisions[id] = result["revision"].toInteger();
        }
        if (generation != m_generation) {
            // Other navigation took over before the view arrived; the list this
            // switch was waiting for will not come from here.
            if (id == m_account && m_loading && m_listGeneration == listGeneration) { m_loading = false; emit loadingChanged(); }
            resumeAccountRemovalAfterView(id, generation, false); return;
        }
        const auto previousSelected = m_selected;
        auto view = m_views.value(id).toMap();
        if (m_draftTransferDestination["account"].toString() == id) {
            remember("selectedDraft", m_draftTransferDestination["draft_id"].toString());
            remember("selected", QString{}); remember("folder", QStringLiteral("drafts"));
            remember("replyOpen", true); remember("readerY", 0);
            view = m_views.value(id).toMap(); m_draftTransferDestination = {};
        }
        // A view with nothing open keeps the thread shown from memory.
        const auto saved = view["selected"].toString();
        const bool shown = saved.isEmpty() && !previousSelected.isEmpty()
            && std::any_of(m_conversations.cbegin(), m_conversations.cend(), [&](const QVariant &row) { return row.toMap().value("id") == previousSelected; });
        m_query = view["query"].toString(); m_selected = shown ? previousSelected : saved;
        m_folder = view.value("folder", "inbox").toString();
        // A saved view left on all mail with no search reopens the Inbox.
        if (m_folder == u"all" && m_query.trimmed().isEmpty()) { m_folder = "inbox"; remember("folder", m_folder); }
        m_category = view.value("category").toString();
        m_filters = view.value("filters").toMap();
        QStringList sections, open;
        for (const auto &section : view.value("collapsedSections").toStringList())
            if (fixedSection(section) && !sections.contains(section)) sections.append(section);
        for (const auto &section : view.value("openSections").toStringList())
            if (olderSection(section) && !open.contains(section) && open.size() < 256) open.append(section);
        m_collapsedGroups = sections; m_openSections = open; m_searchFolds = false;
        followSearchFolds(false);
        convertLegacyFilters();
        emit recentSearchesChanged();
        if (m_selected != previousSelected) {
            m_conversation.clear(); restoreConversation(id, m_selected); emit conversationChanged();
        }
        emit queryChanged(); emit presentationChanged();
        loadConversations();
        const auto restoredDraft = view.value("selectedDraft").toString();
        if (!restoredDraft.isEmpty()) openDraft(restoredDraft, true);
        else if (!m_selected.isEmpty()) loadConversation(true);
        resumeAccountRemovalAfterView(id, generation, ok);
        // Combined calendar scope is independent of the selected mailbox. Its
        // initial preference load, calendar changes and polling own refreshes.
        // Hydrate the restored reader before account metadata and captures.
        QScopedValueRollback<bool> origin(m_automaticReadScope, true);
        loadCategories(); loadCaptures();
    });
}

void MailBackend::setQuery(const QString &value) {
    if (value == m_query) return;
    m_queryActivity.start();
    const bool wasSearching = !m_query.trimmed().isEmpty();
    m_query = value; m_pinnedRow.clear(); m_pinnedIndex = -1; ++m_listGeneration; remember("query", value);
    followSearchFolds(wasSearching);
    // A search seen moments ago, or the mailbox a cleared search returns to,
    // shows before the position restore that follows this change; Core's
    // answer still waits for typing to pause.
    m_queryShown = showInstantView(m_filters, m_category);
    // Rows on screen follow the search's folds at once.
    if (!m_queryShown && m_folder == u"inbox" && !m_query.trimmed().isEmpty() != wasSearching && publishConversations(m_conversations)) emit conversationsChanged();
    emit queryChanged(); m_searchTimer.start();
    // All mail has no tab of its own: it is only ever a search's scope, so
    // the mailbox comes back when the search is cleared.
    if (m_folder == u"all" && wasSearching && m_query.trimmed().isEmpty()) setFolder(m_folderBeforeAll);
}
void MailBackend::setFolder(const QString &value) {
    if (!accountNavigationAllowed()) return;
    if (value != "inbox" && value != "sent" && value != "all" && value != "drafts" && value != "trash" && value != "spam") return;
    if (m_folder == value) return;
    m_queryActivity.start();
    const auto view = folderView(value);
    if (value == u"all") m_folderBeforeAll = m_folder == u"sent" ? QStringLiteral("sent") : QStringLiteral("inbox");
    m_folder = value; m_pinnedRow.clear(); m_pinnedIndex = -1;
    m_filters = view.filters; m_category = view.category; remember("filters", m_filters); remember("category", m_category);
    // Spam is read live each visit, so it is not the view a restart reopens.
    if (value != "spam") remember("folder", value);
    if (!m_binCounts.isEmpty()) { m_binCounts.clear(); emit binCountsChanged(); }
    emit queryChanged(); rescope(m_filters, m_category);
    // Another folder's rows are never drawn as this one's: with nothing saved
    // to show at once, the list is empty until this folder's rows arrive.
    if (m_conversationModel.scope() != listScope()) {
        m_conversations.clear(); m_inboxSections.clear(); m_unloadedItems = 0;
        m_conversationModel.replace(listScope(), {}); emit conversationsChanged();
    }
    if (value == "trash") refreshBinCounts();
}
void MailBackend::setCategory(const QString &value) {
    if (m_category == value) return;
    m_queryActivity.start();
    const auto previous = m_category;
    m_category = value; m_pinnedRow.clear(); m_pinnedIndex = -1; remember("category", value); emit queryChanged();
    rescope(m_filters, previous);
}
bool MailBackend::sectionCollapsed(const QString &section) const {
    return m_collapsedGroups.contains(section) || (!m_searchFolds && olderSection(section) && !m_openSections.contains(section));
}
// Entering a search opens every section; changing it starts its folds anew;
// clearing it brings back the mailbox's own.
void MailBackend::followSearchFolds(bool wasSearching) {
    const bool searching = !m_query.trimmed().isEmpty();
    if (searching && !wasSearching) { m_savedCollapsedGroups = m_collapsedGroups; m_savedOpenSections = m_openSections; }
    if (searching) { m_searchFolds = true; m_collapsedGroups.clear(); m_openSections.clear(); }
    else if (wasSearching) { m_searchFolds = false; m_collapsedGroups = m_savedCollapsedGroups; m_openSections = m_savedOpenSections; }
}
void MailBackend::setSectionCollapsed(const QString &section, bool collapsed) {
    if (!validSection(section) || sectionCollapsed(section) == collapsed) return;
    auto groups = m_collapsedGroups, open = m_openSections;
    if (fixedSection(section) || m_searchFolds) { if (collapsed) groups.append(section); else groups.removeAll(section); }
    else if (collapsed) open.removeAll(section);
    else if (open.size() < 256) open.append(section);
    else return;
    setSections(groups, open);
}
void MailBackend::setSections(const QStringList &collapsed, const QStringList &open) {
    m_queryActivity.start();
    const auto previousCollapsed = m_collapsedGroups, previousOpen = m_openSections;
    m_collapsedGroups = collapsed; m_openSections = open; m_pinnedRow.clear(); m_pinnedIndex = -1;
    // A search's folds are its own and are not saved with the mailbox.
    if (!m_searchFolds) { remember("collapsedSections", collapsed); remember("openSections", open); }
    ++m_listGeneration;
    // Hide or show the sections from rows in memory now; the refresh then
    // reconciles them with Core and refills the page.
    if (m_folder == "inbox") applyCollapsedSections(previousCollapsed, previousOpen);
    emit queryChanged();
    if (m_folder == "inbox") loadConversations(false, true);
}
QString MailBackend::DoneSections::of(const QString &latest) const {
    const auto at = QDateTime::fromString(latest, Qt::ISODate);
    if (!at.isValid()) return QStringLiteral("done:undated");
    const auto day = at.toTimeZone(zone).date();
    if (day == today) return QStringLiteral("done:today");
    if (day >= week) return QStringLiteral("done:week");
    if (day.year() == today.year() && day.month() == today.month()) return QStringLiteral("done:month");
    return u"done:" + day.toString(u"yyyy-MM");
}
MailBackend::DoneSections MailBackend::doneSections() const {
    const QTimeZone zone(mailMonthZone().toUtf8());
    const auto today = m_mailToday.isValid() ? m_mailToday : clockNow().toTimeZone(zone).date();
    const auto start = std::max<qsizetype>(0, weekdays.indexOf(m_preferences.value("mail_week_start").toString()));
    return {zone, today.addDays(-((today.dayOfWeek() - 1 - start + 7) % 7)), today, weekdays[start]};
}
// Today, This Week and This Month move with the date and the chosen weekday.
void MailBackend::refreshDoneSections() {
    if (m_folder != u"inbox" || m_account.isEmpty()) return;
    if (publishConversations(m_conversations)) emit conversationsChanged();
    loadConversations(false, true);
}
QString MailBackend::rowSection(const QVariantMap &row, const DoneSections &done) const {
    auto section = row.value("display_group").toString();
    if (section.isEmpty()) section = localGroup(row);
    if (section.isEmpty()) section = row.value("group").toString();
    if (section != u"done") return section;
    return done.of(row.value("latest_at").toString());
}
QString MailBackend::localGroup(const QVariantMap &row) {
    return row.value("local_flags").toBool() ? flagGroup(row) : QString();
}
QString MailBackend::flagGroup(const QVariantMap &row) {
    if (!row.contains("unread") || !row.contains("group") || row.value("remote").toBool()) return {};
    return row.value("unread").toBool() ? QStringLiteral("review") : row.value("starred").toBool() ? QStringLiteral("held") : QStringLiteral("done");
}
QString MailBackend::countedSection(const QVariantMap &row, const DoneSections &done) const {
    if (row.value("uncounted").toBool()) return {};
    auto group = row.value("pinned_from").toString();
    if (group.isEmpty()) group = row.value("group").toString();
    return group == u"done" ? done.of(row.value("latest_at").toString()) : group;
}
QString MailBackend::pinnedGroup() const {
    if (m_pinnedIndex < 0 || m_pinnedRow.isEmpty()) return {};
    // Where it was shown when opened: Core's group for it may be older.
    const auto section = m_pinnedRow.value("section").toString();
    if (!section.isEmpty()) return section.startsWith(u"done:") ? QStringLiteral("done") : section;
    return m_pinnedRow.value("display_group", m_pinnedRow["group"]).toString();
}
void MailBackend::placeMovedRow(QVariantList &rows, const QVariantMap &row) {
    const auto section = row.value("section").toString(), order = sectionOrder(section), id = row.value("id").toString();
    const auto latest = QDateTime::fromString(row.value("latest_at").toString(), Qt::ISODate);
    // Core's order within a section: newest first, then by identity.
    qsizetype index = 0;
    for (; index < rows.size(); ++index) {
        const auto other = rows[index].toMap();
        const auto otherOrder = sectionOrder(other.value("section").toString());
        if (otherOrder > order) break;
        if (otherOrder < order || other.value("pinned").toBool() || other.value("leaving").toBool()) continue;
        const auto otherLatest = QDateTime::fromString(other.value("latest_at").toString(), Qt::ISODate);
        if (otherLatest < latest || (otherLatest == latest && other.value("id").toString() > id)) break;
    }
    if (!sectionCollapsed(section) && (index < rows.size() || !hasMore())) { rows.insert(index, row); return; }
    // Not shown: its new section counts it, and the one Core still holds it in does not.
    const auto counted = row.value("counted_section").toString();
    if (counted.isEmpty()) return;
    ++m_sectionAdjust[section]; --m_sectionAdjust[counted];
}
void MailBackend::noteLocalMail(const QString &account, const QString &id, const QString &method, const QJsonObject &params) {
    const bool flags = method == u"flag" && (params.contains("read") || params.contains("starred"));
    const auto action = params["action"].toString();
    // Filing that takes the conversation out of the folder being shown.
    const bool gone = method == u"mail_filing" && account == m_account
        && (m_folder == u"trash" ? action == u"restore" : action == u"trash" || (action == u"archive" && m_folder == u"inbox"));
    if (!flags && !gone) return;
    auto &change = m_localMail[account + u'\n' + id];
    if (params.contains("read")) { change.read = true; change.unread = !params["read"].toBool(); }
    if (params.contains("starred")) { change.star = true; change.starred = params["starred"].toBool(); }
    if (method == u"mail_filing") change.gone = gone;
    ++change.pending; change.confirmed = -1;
}
void MailBackend::confirmLocalMail(const QString &account, const QString &id, bool ok) {
    const auto change = m_localMail.find(account + u'\n' + id);
    if (change == m_localMail.end()) return;
    // A refused change is dropped: the refresh that follows shows what is stored.
    if (!ok) { m_localMail.erase(change); return; }
    if (change->pending > 0 && --change->pending == 0) change->confirmed = m_listReads;
}
void MailBackend::applyLocalMail(QVariantList &rows) {
    if (m_localMail.isEmpty()) return;
    const auto prefix = m_account + u'\n';
    const bool inbox = m_folder == u"inbox";
    const auto done = inbox ? doneSections() : DoneSections{};
    for (auto value = rows.begin(); value != rows.end();) {
        const auto row = value->toMap();
        const auto change = m_localMail.constFind(prefix + row.value("id").toString());
        if (change == m_localMail.cend()) { ++value; continue; }
        if (change->gone && !row.value("leaving").toBool()) {
            if (const auto counted = countedSection(row, done); inbox && !counted.isEmpty()) --m_sectionAdjust[counted];
            value = rows.erase(value); continue;
        }
        const bool unread = change->read ? change->unread : row.value("unread").toBool();
        const bool starred = change->star ? change->starred : row.value("starred").toBool();
        if (row.contains("unread") && (unread != row.value("unread").toBool() || starred != row.value("starred").toBool() || !row.value("local_flags").toBool())) {
            auto shown = row; shown["unread"] = unread; shown["starred"] = starred; shown["local_flags"] = true; *value = shown;
        }
        ++value;
    }
}
void MailBackend::applyCollapsedSections(const QStringList &previousCollapsed, const QStringList &previousOpen) {
    const auto lifecycle = lifecycleAccount(m_account).value("lifecycle").toMap().value("revision").toLongLong();
    const auto wasCollapsed = [&](const QString &section) {
        return previousCollapsed.contains(section) || (!m_searchFolds && olderSection(section) && !previousOpen.contains(section));
    };
    auto rows = m_conversations;
    // A collapsed section's rows leave the list and are kept for its expand.
    QStringList folding;
    for (const auto &value : std::as_const(rows)) {
        const auto section = value.toMap().value("section").toString();
        if (!folding.contains(section) && sectionCollapsed(section) && !wasCollapsed(section)) folding.append(section);
    }
    for (const auto &section : std::as_const(folding)) {
        QVariantList kept;
        rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const QVariant &value) {
            const auto row = value.toMap();
            if (row.value("pinned").toBool() || row.value("section").toString() != section) return false;
            kept.append(value);
            return true;
        }), rows.end());
        if (kept.isEmpty()) continue;
        const int cost = int(kept.size());
        m_sectionRows.insert(viewKey(currentView(), {}, {}) + u'\n' + section, new SectionRows{std::move(kept), lifecycle}, cost);
    }
    // An expanded section gets back rows kept at its collapse or prefetched.
    for (const auto &section : previousCollapsed + m_openSections) {
        if (!wasCollapsed(section) || sectionCollapsed(section)) continue;
        const std::unique_ptr<SectionRows> kept(m_sectionRows.take(viewKey(currentView(), {}, {}) + u'\n' + section));
        if (!kept || kept->lifecycle != lifecycle) continue;
        QSet<QString> ids;
        for (const auto &value : std::as_const(rows)) ids.insert(value.toMap().value("id").toString());
        const auto order = sectionOrder(section);
        auto index = std::find_if(rows.cbegin(), rows.cend(), [&order](const QVariant &value) {
            return sectionOrder(value.toMap().value("section").toString()) > order;
        }) - rows.cbegin();
        for (const auto &value : std::as_const(kept->rows)) {
            if (ids.contains(value.toMap().value("id").toString())) continue;
            rows.insert(index++, value);
        }
    }
    // Headers and empty sections follow the folds even when no rows moved.
    if (publishConversations(std::move(rows))) emit conversationsChanged();
}
void MailBackend::prefetchSection(const QString &section) {
    if (!m_connected || m_shutdown || m_account.isEmpty() || m_folder != u"inbox" || !validSection(section) || !sectionCollapsed(section)) return;
    const auto account = m_account, key = viewKey(currentView(), {}, {}) + u'\n' + section;
    const auto lifecycle = lifecycleAccount(account).value("lifecycle").toMap().value("revision").toLongLong();
    if (const auto kept = m_sectionRows.object(key); (kept && kept->lifecycle == lifecycle) || m_sectionPrefetches.contains(key)) return;
    // Every other section collapsed, so the page holds only this one's rows.
    // Older months stay folded unless this is one of them.
    QStringList others, open;
    for (const char *fixed : {"review", "held", "done:today", "done:week", "done:month"})
        if (section != QLatin1String(fixed)) others << QString::fromLatin1(fixed);
    if (!section.startsWith(u"done:")) others << QStringLiteral("done");
    else if (olderSection(section)) open << section;
    const auto params = listParams(others, open);
    m_sectionPrefetches.insert(key);
    QScopedValueRollback<bool> origin(m_automaticReadScope, true);
    request("conversations", account, params, [this, account, section, key, lifecycle](auto result, bool ok) {
        m_sectionPrefetches.remove(key);
        if (!ok || account != m_account || !sectionCollapsed(section)
            || lifecycle != lifecycleAccount(account).value("lifecycle").toMap().value("revision").toLongLong()) return;
        const auto done = doneSections();
        QVariantList rows;
        for (const auto &value : result["conversations"].toArray().toVariantList()) {
            auto row = value.toMap();
            const auto shown = rowSection(row, done);
            if (shown != section) continue;
            row["section"] = shown;
            rows.append(row);
        }
        if (rows.isEmpty()) return;
        const int cost = int(rows.size());
        m_sectionRows.insert(key, new SectionRows{std::move(rows), lifecycle}, cost);
    });
}
// The search box is the one place that shows what filters the list. Filters an
// older build saved that no control shows any more become search text; saved
// date limits outside Sent are dropped.
void MailBackend::convertLegacyFilters() {
    QStringList parts;
    const auto exact = m_filters.take("exact_sender").toString(), sender = m_filters.take("sender").toString();
    if (!exact.isEmpty()) parts << u"from:" + exact;
    if (!sender.isEmpty() && sender.compare(exact, Qt::CaseInsensitive) != 0) parts << u"from:" + sender;
    const auto status = m_filters.take("status").toString();
    if (status == u"review" || status == u"done") parts << u"is:" + status;
    else if (status == u"held") parts << QStringLiteral("is:delayed");
    const auto attachment = m_filters.take("has_attachment");
    if (attachment.isValid() && attachment.toBool()) parts << QStringLiteral("has:attachment");
    const bool dated = m_folder != u"sent" && (m_filters.remove("after") | m_filters.remove("before"));
    if (parts.isEmpty() && !attachment.isValid() && status.isEmpty() && exact.isEmpty() && sender.isEmpty() && !dated) return;
    if (!parts.isEmpty()) { m_query = (m_query.trimmed() + u' ' + parts.join(u' ')).trimmed(); remember("query", m_query); }
    remember("filters", m_filters);
}
void MailBackend::commitSearch(const QString &text) {
    const auto search = text.trimmed();
    if (search.isEmpty() || search.size() > 512 || search.contains(u'\n') || search.contains(u'\r')) return;
    auto recent = recentSearches();
    recent.removeAll(search); recent.prepend(search);
    while (recent.size() > 6) recent.removeLast();
    remember("recentSearches", recent); emit recentSearchesChanged(); emit presentationChanged();
}
void MailBackend::removeRecentSearch(const QString &text) {
    auto recent = recentSearches();
    if (!recent.removeAll(text)) return;
    remember("recentSearches", recent); emit recentSearchesChanged(); emit presentationChanged();
}
void MailBackend::requestSearchPeople(const QString &part, const QString &role) {
    if (!m_connected || m_account.isEmpty()) return;
    const auto account = m_account; const int generation = ++m_searchPeopleGeneration;
    const auto side = role == u"recipient" ? QStringLiteral("recipient") : QStringLiteral("sender");
    request("search_senders", account, {{"query", part.left(320)}, {"folder", m_folder}, {"role", side}, {"limit", 5}},
        [this, account, part, side, generation](auto result, bool ok) {
            if (account != m_account || generation != m_searchPeopleGeneration) return;
            m_searchPeople = ok ? result["people"].toArray().toVariantList() : QVariantList{};
            m_searchPeopleQuery = side + u':' + part; emit searchPeopleChanged();
        });
}
// A list or draft response reports how Core read the search text. An
// unreadable text keeps the rows shown and explains itself in the dropdown.
// Responses for older text are dropped by generation, so `text` names the
// current query; the dropdown shows a reading only for the text it was of.
void MailBackend::readSearchResult(const QJsonObject &result, bool ok) {
    auto terms = ok ? result["search_terms"].toObject().toVariantMap() : QVariantMap{};
    if (!ok || !terms.isEmpty()) terms["text"] = m_query;
    const auto error = ok ? QString{} : result["message"].toString();
    if (terms == m_searchTerms && error == m_searchError) return;
    m_searchTerms = terms; m_searchError = error; emit searchTermsChanged();
}
void MailBackend::loadCategories() {
    if (!m_connected || m_account.isEmpty()) return;
    const auto account = m_account;
    request("categories", account, {}, [this, account](auto result, bool ok) {
        if (!ok || account != m_account) return;
        const auto categories = result["categories"].toArray().toVariantList();
        if (categories != m_categories) { m_categories = categories; emit categoriesChanged(); }
        if (auto cached = m_mailViewCache.object(account); cached && cached->scope == mailViewScope()) cacheMailView();
    });
}

QString MailBackend::mailMonthZone() const {
    const auto id = QString::fromUtf8(QTimeZone::systemTimeZoneId());
    return id.contains(u'/') ? id : QStringLiteral("UTC");
}
QString MailBackend::listScope() const {
    return QString::fromUtf8(QJsonDocument(QJsonObject{{"account", m_account}, {"folder", m_folder}, {"query", m_query}}).toJson(QJsonDocument::Compact));
}
bool MailBackend::publishConversations(QVariantList rows) {
    // Inbox rows name their section; Done rows split by the date of their
    // latest message, in the same zone and week Core counts them in.
    // What the person just did shows on its rows whatever this list says: it
    // may have been read before Core applied the change.
    applyLocalMail(rows);
    if (m_folder == u"inbox") {
        const auto done = doneSections();
        const auto keptId = pinnedGroup() == u"review" ? m_pinnedRow.value("id").toString() : QString();
        QList<std::pair<QString, QVariant>> ordered;
        ordered.reserve(rows.size());
        QList<QVariantMap> moved;
        bool sorted = true;
        for (auto &value : rows) {
            auto row = value.toMap();
            bool edited = false;
            const auto local = localGroup(row), group = local.isEmpty() ? row.value("group").toString() : local;
            bool held = row.value("pinned").toBool() || row.value("leaving").toBool();
            // The open conversation stays in To review from the moment it is
            // read, without waiting for a list that says it was.
            if (!held && !keptId.isEmpty() && !group.isEmpty() && group != u"review" && row.value("id").toString() == keptId) {
                row["pinned"] = true; row["display_group"] = QStringLiteral("review"); held = edited = true;
            }
            const auto section = rowSection(row, done), before = row.value("section").toString();
            if (before != section) { row["section"] = section; edited = true; }
            // A row still counts in Core's totals for the section Core has it
            // in. Only a row shown elsewhere than Core's group can differ.
            QString counted;
            if (!local.isEmpty() || row.contains("display_group") || row.contains("pinned_from")) {
                counted = countedSection(row, done);
                if (counted == section) counted.clear();
            }
            if (row.value("counted_section").toString() != counted) {
                if (counted.isEmpty()) row.remove("counted_section"); else row["counted_section"] = counted;
                edited = true;
            }
            if (edited) value = row;
            // Read, Done or Delay taken here moved it to another group: it
            // takes its place there now, and the next list from Core confirms it.
            const auto was = before.isEmpty() ? row.value("group").toString() : before.startsWith(u"done:") ? QStringLiteral("done") : before;
            if (!held && !local.isEmpty() && was != local) { moved.append(row); continue; }
            ordered.append({sectionOrder(section), value});
            if (ordered.size() > 1 && ordered[ordered.size() - 2].first > ordered.last().first) sorted = false;
        }
        // A section is never split: a kept row placed among another section's
        // rows joins its own, keeping its place among them.
        if (!sorted) std::stable_sort(ordered.begin(), ordered.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
        if (!sorted || !moved.isEmpty()) {
            rows.clear();
            for (auto &entry : ordered) rows.append(std::move(entry.second));
            for (const auto &row : std::as_const(moved)) placeMovedRow(rows, row);
        }
    }
    // The protocol-facing list remains authoritative. Only the native view uses
    // a stable model, whose changes must observe the same final row projection.
    // A search starts a new list, placed by the saved list position. Collapsing
    // a section, a filter or a label changes rows, not the view, so they diff
    // in place: rows still shown keep their delegates and the list its place.
    const auto scope = listScope().toUtf8();
    // These fields already fit one accepted IPC frame. Keep the complete,
    // deterministic serialization, with bounded room for its wrapper keys.
    const auto reject = [this](const QString &error) {
        m_conversations.clear(); m_inboxSections.clear(); m_unloadedItems = 0;
        m_conversationModel.replace({}, {});
        emit conversationsChanged();
        fail(error);
        return false;
    };
    if (scope.size() > 2 * maxFrame) return reject("The mail view context is too large to display.");
    m_conversations = std::move(rows);
    if (!m_conversationModel.replace(QString::fromUtf8(scope), listItems(conversations()))) {
        return reject("The local engine returned missing or duplicate mail row identities.");
    }
    return true;
}

QVariantList MailBackend::listItems(const QVariantList &rows) {
    m_inboxSections.clear(); m_unloadedItems = 0;
    if (m_folder != u"inbox") return rows;
    struct Section { QString key, order; int count = 0; bool open = true; QVariantList rows; int loaded = 0; bool stays = false; int leavingKept = 0; };
    QList<Section> sections;
    QHash<QString, qsizetype> at;
    const auto add = [&](const QString &key, int count) {
        at.insert(key, sections.size());
        sections.append({key, sectionOrder(key), count, !sectionCollapsed(key)});
    };
    // Core's counts, with each conversation counted where it shows: the kept
    // one, and those a change made here moved before Core's list says so.
    auto kept = m_sectionAdjust;
    for (const auto &value : rows) {
        const auto row = value.toMap();
        const auto counted = row.value("counted_section").toString();
        if (counted.isEmpty() && !row.value("uncounted").toBool()) continue;
        ++kept[row.value("section").toString()];
        if (!counted.isEmpty()) --kept[counted];
    }
    const auto summaryCounts = m_querySummary.value("filtered_group_counts");
    if (summaryCounts.metaType().id() == QMetaType::QVariantMap) {
        const auto counts = summaryCounts.toMap();
        const bool filtering = !m_query.isEmpty() || !m_filters.isEmpty() || !m_category.isEmpty();
        // To review and Delayed stay while browsing, even when empty; a search
        // or filter shows only sections with matches.
        for (const auto *fixed : {"review", "held"}) {
            const auto key = QString::fromLatin1(fixed);
            const int count = std::max(0, counts.value(key).toInt() + kept.value(key));
            if (!filtering || count > 0) { add(key, count); sections.last().stays = !filtering; }
        }
        for (const auto &value : m_querySummary.value("done_months").toList()) {
            const auto key = u"done:" + value.toMap().value("month").toString();
            const int count = std::max(0, value.toMap().value("count").toInt() + kept.value(key));
            if (count > 0 && !at.contains(key)) add(key, count);
        }
    }
    for (const auto &value : rows) {
        const auto row = value.toMap();
        const auto key = row.value("section").toString();
        if (!at.contains(key)) add(key, 0);
        auto &section = sections[at.value(key)];
        if (!section.open) continue;
        section.rows.append(value);
        if (!row.value("leaving").toBool()) ++section.loaded;
        else if (row.value("pinned").toBool()) ++section.leavingKept;
    }
    // Found only through its rows: counted by them.
    for (auto &section : sections) section.count = std::max(section.count, section.loaded);
    std::stable_sort(sections.begin(), sections.end(), [](const Section &a, const Section &b) { return a.order < b.order; });
    // While older mail is still to load, headers show down to the section
    // whose rows come next: the one the loaded rows end in when it has more,
    // else the next open one with mail. Folded and empty sections before it
    // get no rows, so they show now; the rest wait below with the rows.
    const bool more = hasMore();
    qsizetype through = sections.size() - 1;
    if (more) {
        qsizetype last = 0;
        for (qsizetype i = 0; i < sections.size(); ++i) if (!sections[i].rows.isEmpty()) last = i;
        for (qsizetype i = last; i < sections.size(); ++i)
            if (sections[i].open && sections[i].count > sections[i].loaded) { through = i; break; }
    }
    QVariantList items;
    items.reserve(rows.size() * cardSlices + sections.size() * (titleSlices + 1));
    // An item and the empty slices after it, which it draws over. A row's
    // slices fold with it.
    const auto sliced = [&](const QVariantMap &item, int count) {
        items.append(item);
        const auto id = item.value("id").toString();
        for (int n = 1; n < count; ++n)
            items.append(QVariantMap{{"id", u"slice:" + QString::number(n) + u':' + id}, {"account", m_account}, {"section", item.value("section")},
                {"item_type", QStringLiteral("slice")}, {"leaving", item.value("leaving").toBool()}});
    };
    for (qsizetype i = 0; i < sections.size(); ++i) {
        const auto &section = sections[i];
        m_inboxSections.append(QVariantMap{{"key", section.key}, {"count", section.count}});
        if (i > through) {
            if (more) m_unloadedItems += titleSlices + (!section.open ? 0 : section.count > 0 ? section.count * cardSlices : 1);
            continue;
        }
        sliced(QVariantMap{{"id", u"section:" + section.key}, {"account", m_account}, {"section", section.key}, {"item_type", QStringLiteral("header")}}, titleSlices);
        // An open section with no mail says so under its title, in one more
        // slice. So does one whose last row is folding out: the slice grows
        // as the row folds away below it.
        const bool empty = section.open && ((section.count == 0 && section.rows.isEmpty())
            || (section.stays && section.loaded == 0 && section.leavingKept > 0 && section.count - section.leavingKept <= 0));
        if (empty) items.append(QVariantMap{{"id", u"empty:" + section.key}, {"account", m_account}, {"section", section.key},
            {"item_type", QStringLiteral("empty")}, {"emerging", !section.rows.isEmpty()}});
        for (const auto &row : section.rows) sliced(row.toMap(), cardSlices);
        if (i == through && more && section.open) m_unloadedItems += std::max(0, section.count - section.loaded) * cardSlices;
    }
    // No counts from Core yet: the rest of the view by its total.
    if (more && sections.isEmpty()) m_unloadedItems = std::max(0, m_querySummary.value("filtered_conversation_count").toInt() - int(rows.size())) * cardSlices;
    return items;
}

QVariantMap MailBackend::mailViewScope() const {
    return {{"folder", m_folder}, {"query", m_query}, {"category", m_category}, {"filters", m_filters},
        {"collapsed_groups", m_collapsedGroups}, {"open_sections", m_openSections}};
}

void MailBackend::cacheMailView() {
    if (m_account.isEmpty() || m_folder == "drafts" || m_folder == "spam" || accountArchived()) return;
    // Two small byte-bounded caches, independent of total mailbox size. Keep
    // pagination metadata with the exact list; a stale cursor is revalidated.
    const auto bytes = QJsonDocument(QJsonObject{{"rows", QJsonArray::fromVariantList(m_conversations)},
        {"summary", QJsonObject::fromVariantMap(m_querySummary)}, {"categories", QJsonArray::fromVariantList(m_categories)}}).toJson(QJsonDocument::Compact).size();
    if (bytes > 2 * maxFrame) { m_mailViewCache.remove(m_account); return; }
    auto entry = new MailViewSnapshot{mailViewScope(), m_querySummary, m_conversations, m_categories,
        lifecycleAccount(m_account).value("lifecycle").toMap().value("revision").toLongLong(), m_nextOffset, m_nextCursor};
    m_mailViewCache.insert(m_account, entry, int(bytes + 512));
}

bool MailBackend::restoreMailView() {
    auto cached = m_mailViewCache.object(m_account);
    const auto view = m_views.value(m_account).toMap();
    if (!cached || accountArchived() || !view.value("selectedDraft").toString().isEmpty()
        || cached->lifecycle != lifecycleAccount(m_account).value("lifecycle").toMap().value("revision").toLongLong()) return false;
    const QVariantMap wanted{{"folder", view.value("folder", "inbox")}, {"query", view.value("query", "")},
        {"category", view.value("category", "")}, {"filters", view.value("filters", QVariantMap{})},
        {"collapsed_groups", cached->scope.value("collapsed_groups")}, {"open_sections", cached->scope.value("open_sections")}};
    if (cached->scope != wanted) return false;
    m_folder = wanted.value("folder").toString(); m_query = wanted.value("query").toString();
    m_category = wanted.value("category").toString(); m_filters = wanted.value("filters").toMap();
    m_collapsedGroups = wanted.value("collapsed_groups").toStringList();
    m_openSections = wanted.value("open_sections").toStringList();
    // A search's folds are what was cached; the mailbox's own come back
    // when it is cleared.
    m_searchFolds = !m_query.trimmed().isEmpty();
    m_savedCollapsedGroups = m_searchFolds ? view.value("collapsedSections").toStringList() : QStringList{};
    m_savedOpenSections = m_searchFolds ? view.value("openSections").toStringList() : QStringList{};
    m_selected = view.value("selected").toString();
    m_querySummary = cached->summary; m_sectionAdjust.clear(); m_categories = cached->categories;
    m_nextOffset = cached->nextOffset; m_nextCursor = cached->nextCursor;
    if (!publishConversations(cached->rows)) return false;
    // As a loaded list does, open the first thread when none was open, so the
    // reader never says nothing is open while the list is on screen. Showing it
    // is not reading it.
    if (m_selected.isEmpty() && !m_conversations.isEmpty()) m_selected = m_conversations.first().toMap().value("id").toString();
    restoreConversation(m_account, m_selected);
    return true;
}

void MailBackend::cacheConversation(const QString &account, const QString &id, const QVariantMap &data, qint64 lifecycle) {
    if (account.isEmpty() || id.isEmpty() || data.isEmpty() || accountRemoved(account)
        || lifecycle != lifecycleAccount(account).value("lifecycle").toMap().value("revision").toLongLong()) return;
    const auto key = qMakePair(account, id);
    const auto prior = m_readerCache.object(key);
    if (prior && prior->lifecycle == lifecycle && prior->data.value("revision").toLongLong() > data.value("revision").toLongLong()) return;
    if (prior && prior->lifecycle == lifecycle && prior->data == data) return;
    const auto bytes = QJsonDocument::fromVariant(data).toJson(QJsonDocument::Compact).size();
    if (bytes > maxFrame) return;
    m_readerCache.insert(key, new ReaderSnapshot{data, lifecycle}, int(bytes + 128));
}

bool MailBackend::restoreConversation(const QString &account, const QString &id) {
    const auto cached = m_readerCache.object(qMakePair(account, id));
    if (!cached || accountRemoved(account)
        || cached->lifecycle != lifecycleAccount(account).value("lifecycle").toMap().value("revision").toLongLong()) return false;
    m_conversation = cached->data;
    return true;
}

// The first list page of the current view, with `collapsed` Inbox sections
// and every older month not in `open` left out.
QJsonObject MailBackend::listParams(const QStringList &collapsed, const QStringList &open) const {
    return listParams(collapsed, open, currentView());
}
// The same page for another view of the account.
QJsonObject MailBackend::listParams(const QStringList &collapsed, const QStringList &open, const ListView &view) const {
    QJsonObject params{{"live_paging", true}, {"query", view.query}, {"folder", view.folder}, {"limit", 100}, {"offset", 0}};
    params["grouped"] = view.folder != "sent";
    for (auto it = view.filters.cbegin(); it != view.filters.cend(); ++it) params[it.key()] = QJsonValue::fromVariant(it.value());
    if (view.folder == "inbox") {
        // Done is shown by today, week and month in this computer's zone, like row times.
        const auto done = doneSections();
        params["month_zone"] = mailMonthZone();
        params["done_week_start"] = done.weekStart;
        params["today"] = done.today.toString(Qt::ISODate);
        QJsonArray groups, months, opened;
        for (const auto &section : collapsed) {
            if (section.startsWith(u"done:")) months.append(section.mid(5)); else groups.append(section);
        }
        for (const auto &section : open) opened.append(section.mid(5));
        if (!groups.isEmpty()) params["collapsed_groups"] = groups;
        if (!months.isEmpty()) params["collapsed_months"] = months;
        // A search opens every month; only the folds made during it apply.
        if (view.query.trimmed().isEmpty()) params["open_months"] = opened;
    }
    if (!view.category.isEmpty()) params["category"] = view.category;
    return params;
}
QString MailBackend::viewKey(const ListView &view, const QStringList &collapsed, const QStringList &open) const {
    return QString::fromUtf8(QJsonDocument(QJsonObject{{"account", m_account}, {"folder", view.folder}, {"query", view.query},
        {"category", view.category}, {"filters", QJsonObject::fromVariantMap(view.filters)},
        {"collapsed", QJsonArray::fromStringList(collapsed)}, {"open", QJsonArray::fromStringList(open)}}).toJson(QJsonDocument::Compact));
}
// What choosing `folder` shows from the current view. Day chips are a Sent
// control, so their dates never filter other views unseen; Drafts, Spam and
// Trash show all their mail.
void MailBackend::warmOtherAccounts() {
    if (!m_connected || m_shutdown || m_syntheticProfile) return;
    for (const auto &value : std::as_const(m_accounts)) {
        const auto id = value.toMap().value("id").toString();
        if (id.isEmpty() || id == m_account || accountRemoved(id) || m_mailViewCache.contains(id)) continue;
        const auto lifecycle = lifecycleAccount(id).value("lifecycle").toMap().value("revision").toLongLong();
        QScopedValueRollback<bool> origin(m_automaticReadScope, true);
        request("view_get", id, {}, [this, id, lifecycle](auto result, bool ok) {
            if (!ok || m_shutdown || id == m_account || m_mailViewCache.contains(id)) return;
            // A view saved here since is newer than the engine's copy.
            if (!m_views.contains(id)) { m_views[id] = result["view"].toObject().toVariantMap(); m_viewRevisions[id] = result["revision"].toInteger(); }
            const auto view = m_views.value(id).toMap();
            if (!view.value("selectedDraft").toString().isEmpty()) return;
            const auto folder = view.value("folder", "inbox").toString();
            if (folder == u"drafts" || folder == u"spam") return;
            QStringList collapsed, open;
            for (const auto &section : view.value("collapsedSections").toStringList())
                if (fixedSection(section) && !collapsed.contains(section)) collapsed.append(section);
            for (const auto &section : view.value("openSections").toStringList())
                if (olderSection(section) && !open.contains(section) && open.size() < 256) open.append(section);
            const ListView list{folder, view.value("query").toString(), view.value("filters").toMap(), view.value("category").toString()};
            const QVariantMap scope{{"folder", list.folder}, {"query", list.query}, {"category", list.category}, {"filters", list.filters},
                {"collapsed_groups", collapsed}, {"open_sections", open}};
            QScopedValueRollback<bool> origin(m_automaticReadScope, true);
            // Kept when the visible mailbox changes: it is not that mailbox's list.
            request("conversations", id, listParams(collapsed, open, list), [this, id, lifecycle, scope](auto rows, bool listed) {
                if (!listed || m_shutdown || id == m_account || m_mailViewCache.contains(id)
                    || lifecycle != lifecycleAccount(id).value("lifecycle").toMap().value("revision").toLongLong()) return;
                QScopedValueRollback<bool> origin(m_automaticReadScope, true);
                request("categories", id, {}, [this, id, lifecycle, scope, rows](auto labels, bool labelled) {
                    if (!labelled || m_shutdown || id == m_account || m_mailViewCache.contains(id)) return;
                    const auto list = rows["conversations"].toArray().toVariantList();
                    const auto categories = labels["categories"].toArray().toVariantList();
                    const auto bytes = QJsonDocument(rows).toJson(QJsonDocument::Compact).size();
                    if (bytes > 2 * maxFrame) return;
                    m_mailViewCache.insert(id, new MailViewSnapshot{scope, listSummary(rows), list, categories, lifecycle,
                        rows["next_offset"].isDouble() ? rows["next_offset"].toInt() : -1, rows["next_cursor"].toString()}, int(bytes + 512));
                }, true);
            }, true);
        }, true);
    }
}
MailBackend::ListView MailBackend::folderView(const QString &folder) const {
    ListView view{folder, m_query, m_filters, m_category};
    if (m_folder == u"sent") { view.filters.remove("after"); view.filters.remove("before"); }
    if (folder == u"drafts" || folder == u"spam" || folder == u"trash") { view.filters.clear(); view.category.clear(); }
    return view;
}
// Keeps the current view's rows for a later visit. Rows held in place for
// the open or leaving conversation belong to this moment, not to the view.
void MailBackend::rememberView(const QVariantMap &summary) {
    if (m_folder == u"drafts" || m_folder == u"spam") return;
    QVariantList rows;
    rows.reserve(m_conversations.size());
    for (const auto &value : std::as_const(m_conversations)) {
        const auto row = value.toMap();
        if (!row.value("pinned").toBool() && !row.value("leaving").toBool()) rows.append(value);
    }
    const int cost = int(rows.size()) + 1;
    m_viewRows.insert(viewKey(), new ViewRows{std::move(rows), summary, m_nextOffset, m_mailScopeCount, m_nextCursor,
        lifecycleAccount(m_account).value("lifecycle").toMap().value("revision").toLongLong()}, cost);
}
// Shows the new view before Core answers, when rows in memory allow: a
// recent visit to it, or the rows on screen narrowed by a sender kind or a
// label they carry. Its refresh then reconciles it; counts in a narrowed
// view catch up then.
bool MailBackend::showInstantView(const QVariantMap &previousFilters, const QString &previousCategory) {
    if (m_folder == u"drafts" || m_folder == u"spam") return false;
    const auto lifecycle = lifecycleAccount(m_account).value("lifecycle").toMap().value("revision").toLongLong();
    if (const auto seen = m_viewRows.object(viewKey()); seen && seen->lifecycle == lifecycle) {
        m_querySummary = seen->summary; m_sectionAdjust.clear(); m_nextOffset = seen->nextOffset; m_nextCursor = seen->nextCursor;
        m_mailScopeCount = seen->scopeCount;
        if (publishConversations(seen->rows)) emit conversationsChanged();
        return true;
    }
    auto others = m_filters, before = previousFilters;
    const auto kind = others.take("kind").toString();
    const bool kindAdded = !kind.isEmpty() && !before.contains("kind");
    before.remove("kind");
    const auto labels = m_category.isEmpty() ? QStringList{} : m_category.split(u',');
    const auto previousLabels = previousCategory.isEmpty() ? QStringList{} : previousCategory.split(u',');
    // Fewer labels, or the first one, narrow the view; another label widens it.
    const bool labelsNarrowed = !labels.isEmpty() && labels != previousLabels
        && (previousLabels.isEmpty() || std::all_of(labels.cbegin(), labels.cend(), [&](const QString &id) { return previousLabels.contains(id); }));
    const bool narrowed = others == before && ((kindAdded && labels == previousLabels)
        || (labelsNarrowed && kind == previousFilters.value("kind").toString()));
    if (!narrowed) return false;
    QVariantList rows;
    for (const auto &value : std::as_const(m_conversations)) {
        const auto row = value.toMap();
        if (row.value("pinned").toBool() || row.value("leaving").toBool()) continue;
        if (kindAdded && row.value("kind").toString() != kind) continue;
        if (labelsNarrowed && !rowLabelled(row, labels)) continue;
        rows.append(value);
    }
    m_nextOffset = -1; m_nextCursor.clear();
    if (publishConversations(std::move(rows))) emit conversationsChanged();
    return true;
}
// Shows a new set of mail: at once when rows in memory allow, then as Core
// returns it. Without rows to show, the list marks itself pending.
void MailBackend::rescope(const QVariantMap &previousFilters, const QString &previousCategory) {
    loadRescoped(showInstantView(previousFilters, previousCategory));
}
void MailBackend::loadRescoped(bool shown) {
    loadConversations();
    m_rescopeGeneration = shown ? -1 : m_listGeneration;
    emit loadingChanged();
}
void MailBackend::prefetchView(const ListView &view) {
    if (!m_connected || m_shutdown || m_account.isEmpty() || view.folder == u"drafts" || view.folder == u"spam"
        || view.query.size() > 512) return;
    const auto account = m_account, key = viewKey(view, m_collapsedGroups, m_openSections);
    const auto lifecycle = lifecycleAccount(account).value("lifecycle").toMap().value("revision").toLongLong();
    if (key == viewKey() || m_viewPrefetches.contains(key)) return;
    const auto params = listParams(m_collapsedGroups, m_openSections, view);
    m_viewPrefetches.insert(key);
    QScopedValueRollback<bool> origin(m_automaticReadScope, true);
    request("conversations", account, params, [this, account, key, lifecycle](auto result, bool ok) {
        m_viewPrefetches.remove(key);
        if (!ok || account != m_account
            || lifecycle != lifecycleAccount(account).value("lifecycle").toMap().value("revision").toLongLong()) return;
        auto rows = result["conversations"].toArray().toVariantList();
        const int cost = int(rows.size()) + 1;
        m_viewRows.insert(key, new ViewRows{std::move(rows), listSummary(result),
            result["next_offset"].isDouble() ? result["next_offset"].toInt() : -1,
            result["folder_conversation_count"].toInt(), result["next_cursor"].toString(), lifecycle}, cost);
        // Clicked before this arrived: show it now rather than wait for the
        // click's own load, which then reconciles it.
        if (const auto seen = m_viewRows.object(key); seen && key == viewKey() && listPending()) {
            m_querySummary = seen->summary; m_sectionAdjust.clear(); m_nextOffset = seen->nextOffset; m_nextCursor = seen->nextCursor;
            m_mailScopeCount = seen->scopeCount;
            if (publishConversations(seen->rows)) emit conversationsChanged();
            m_rescopeGeneration = -1; emit loadingChanged();
        }
    });
}
void MailBackend::loadConversations(bool append, bool preserveLoaded) {
    if (!m_connected || m_account.isEmpty()) return;
    if (m_automaticReadScope && !m_listError.isEmpty()) return;
    if (!append && !preserveLoaded) m_browsingOlder = false;
    if (!append && m_folder == "sent") loadOutgoing();
    if (m_folder == "drafts") { loadDraftRows(append, preserveLoaded); return; }
    // Spam is read live from Gmail: store refreshes during sync leave it alone.
    if (m_folder == "spam") { if (append || !preserveLoaded) loadSpamRows(append); return; }
    const int offset = append ? m_nextOffset : 0;
    if (offset < 0) { ++m_listGeneration; return; }
    auto params = listParams(m_collapsedGroups, m_openSections);
    // A refresh of this same list already on its way is not restarted: each
    // would cancel the one before and none would finish while mail keeps
    // changing. It completes, and one more follows it.
    const bool refresh = !append && preserveLoaded;
    if (refresh && m_loading && m_refreshGeneration == m_listGeneration && params == m_refreshParams) {
        m_refreshQueued = true; m_refreshQueuedManual |= !m_automaticReadScope; return;
    }
    const int generation = ++m_listGeneration;
    const QString account = m_account;
    m_refreshQueued = m_refreshQueuedManual = false;
    m_refreshGeneration = refresh ? generation : -1;
    m_refreshParams = refresh ? params : QJsonObject{};
    m_listReadStarted = append ? 0 : ++m_listReads;
    m_listError.clear(); m_loading = true; emit loadingChanged();
    params["offset"] = offset;
    if (append && !m_nextCursor.isEmpty()) { params.remove("offset"); params["cursor"] = m_nextCursor; }
    // Keep visible rows until a refresh has recovered the same page count. Each
    // IPC response remains bounded; a view-state write must not collapse paging.
    // A scroll far past the loaded rows asks for them in one publish, bounded
    // so each stays quick.
    constexpr int maxLoadThrough = 2000;
    const int loaded = int(m_conversations.size());
    const int desired = append ? std::clamp(m_loadThrough, loaded + 100, loaded + maxLoadThrough) : preserveLoaded ? std::max({100, int(m_conversations.size()), m_desiredConversationCount}) : 100;
    m_desiredConversationCount = desired;
    loadConversationPage(account, generation, params, append ? m_conversations : QVariantList{}, desired);
}
void MailBackend::loadConversationPage(const QString &account, int generation, QJsonObject params, QVariantList collected, int desiredCount, int cursorRetries) {
    request("conversations", account, params,
        [this, generation, account, params, collected = std::move(collected), desiredCount, cursorRetries](auto result, bool ok) mutable {
            if (generation != m_listGeneration || account != m_account) return;
            if (ok) m_mailScopeCount = result["folder_conversation_count"].toInt();
            if (!ok && result["code"].toString() == "stale_cursor") {
                if (cursorRetries >= 3) { m_listError = "Mail kept changing during pagination. Retry loading more."; finishListLoad(); fail(m_listError); return; }
                params.remove("cursor"); params["offset"] = 0;
                loadConversationPage(account, generation, params, {}, desiredCount, cursorRetries + 1); return;
            }
            if (!ok && result["code"].toString() == "invalid_request" && !params.contains("cursor") && params["offset"].toInt() == 0
                && !params["query"].toString().trimmed().isEmpty()) {
                readSearchResult(result, false); finishListLoad(); return;
            }
            if (ok && collected.isEmpty()) readSearchResult(result, true);
            if (ok) {
                const auto previousSummary = m_querySummary;
                m_querySummary = listSummary(result);
                const auto list = result["conversations"].toArray().toVariantList();
                QSet<QString> ids;
                for (const auto &row : collected) ids.insert(row.toMap().value("id").toString());
                for (const auto &row : list) if (!ids.contains(row.toMap().value("id").toString())) {
                    ids.insert(row.toMap().value("id").toString()); collected.append(row);
                }
                const auto next = result["next_offset"].isDouble() ? result["next_offset"].toInt() : -1;
                if (next >= 0 && (list.isEmpty() || (!params["cursor"].toString().isEmpty() && result["next_cursor"] == params["cursor"]))) {
                    m_listError = "Older mail did not advance. Retry loading.";
                    finishListLoad(); return;
                }
                if (!list.isEmpty() && next > params["offset"].toInt() && collected.size() < desiredCount) {
                    params["offset"] = next;
                    const auto cursor = result["next_cursor"].toString();
                    if (!cursor.isEmpty()) { params.remove("offset"); params["cursor"] = cursor; }
                    loadConversationPage(account, generation, params, std::move(collected), desiredCount, cursorRetries);
                    return;
                }
                const auto previous = m_conversations;
                const auto previousNext = m_nextOffset;
                // The row collapsing out of To review stays there until its animation ends.
                // Placed first: the lookup below keeps an iterator into `collected`.
                if (!m_leavingRow.isEmpty() && m_leavingAccount == m_account && m_folder == u"inbox") {
                    const auto leaving = m_leavingRow.value("id").toString();
                    if (leaving != m_selected || m_leavingRow.value("leave_kind").toString().size()) {
                        collected.erase(std::remove_if(collected.begin(), collected.end(),
                            [&leaving](const QVariant &row) { return row.toMap().value("id").toString() == leaving; }), collected.end());
                        collected.insert(keptRowIndex(collected, previous, m_leavingRow, m_leavingIndex), m_leavingRow);
                    }
                }
                // The open conversation keeps its place while it stays open: read
                // on open leaves it in To review, and a view that no longer returns
                // it (such as an unread filter) keeps it where it was. It moves when
                // another conversation is opened; filing it clears the pin at once.
                const auto returned = std::find_if(collected.begin(), collected.end(),
                    [this](const QVariant &row) { return row.toMap().value("id").toString() == m_selected; });
                if (m_pinnedIndex >= 0 && !m_pinnedRow.isEmpty()) {
                    const auto shown = pinnedGroup();
                    if (returned == collected.end()) {
                        auto pinned = m_pinnedRow;
                        // Core's counts for this view leave it out.
                        pinned["display_group"] = shown; pinned["pinned"] = true; pinned["uncounted"] = true;
                        pinned.remove("counted_section");
                        collected.insert(keptRowIndex(collected, previous, pinned), pinned);
                    } else if (shown == u"review" && returned->toMap().value("group").toString() != u"review") {
                        auto fresh = returned->toMap();
                        collected.erase(returned);
                        // Core counts it in its real section; the view counts it here.
                        fresh["pinned_from"] = fresh.value("group"); fresh["display_group"] = shown; fresh["pinned"] = true;
                        collected.insert(keptRowIndex(collected, previous, fresh), fresh);
                    }
                }
                // Paging is known before publishing: it decides which section
                // headers the list shows and how much it has still to load.
                const auto previousPaging = std::pair{m_nextOffset, m_nextCursor};
                m_nextOffset = next; m_nextCursor = result["next_cursor"].toString();
                // A refresh started after the engine confirmed a change holds
                // it, so the change no longer needs showing over the list.
                if (m_listReadStarted > 0) {
                    const auto prefix = m_account + u'\n';
                    for (auto change = m_localMail.begin(); change != m_localMail.end();) {
                        const bool held = change->pending == 0 && change->confirmed >= 0 && change->confirmed < m_listReadStarted;
                        change = held && change.key().startsWith(prefix) ? m_localMail.erase(change) : std::next(change);
                    }
                }
                m_sectionAdjust.clear();
                if (!publishConversations(std::move(collected))) {
                    std::tie(m_nextOffset, m_nextCursor) = previousPaging;
                    m_querySummary = previousSummary; finishListLoad(); return;
                }
                cacheMailView(); rememberView(m_querySummary);
                if (!m_accountsWarmed) { m_accountsWarmed = true; QTimer::singleShot(1500, this, &MailBackend::warmOtherAccounts); }
                localMailShown();
                if (m_selected.isEmpty() && m_activeDraft.isEmpty() && !m_resolvingDraft && !m_conversations.isEmpty()) selectConversation(m_conversations.first().toMap()["id"].toString());
                if (previous != m_conversations || previousNext != m_nextOffset || previousSummary != m_querySummary) emit conversationsChanged();
            }
            if (!ok) m_listError = result["message"].toString("Could not load older mail. Retry.");
            finishListLoad();
        });
}
// Ends a list read and starts the refresh asked for while it ran.
void MailBackend::finishListLoad() {
    m_loading = false; emit loadingChanged();
    if (!std::exchange(m_refreshQueued, false)) return;
    const bool automatic = !std::exchange(m_refreshQueuedManual, false);
    QMetaObject::invokeMethod(this, [this, automatic] {
        if (!m_connected || m_shutdown || m_loading) return;
        QScopedValueRollback<bool> origin(m_automaticReadScope, automatic);
        loadConversations(false, true);
    }, Qt::QueuedConnection);
}
// Where a kept conversation goes back into a reloaded Inbox: inside its
// section, after the rows of that section that were above it, so a section
// is never split. Other folders keep its old position.
int MailBackend::keptRowIndex(const QVariantList &rows, const QVariantList &shownRows, const QVariantMap &row) const {
    return keptRowIndex(rows, shownRows, row, m_pinnedIndex);
}
int MailBackend::keptRowIndex(const QVariantList &rows, const QVariantList &shownRows, const QVariantMap &kept, int fallback) const {
    if (m_folder != u"inbox") return qMin(fallback, int(rows.size()));
    const auto done = doneSections();
    const auto id = kept.value("id").toString(), section = rowSection(kept, done), order = sectionOrder(section);
    int was = -1;
    for (int i = 0; i < shownRows.size() && was < 0; ++i) if (shownRows[i].toMap().value("id").toString() == id) was = i;
    if (was < 0) was = qMin(fallback, int(shownRows.size()));
    QSet<QString> above;
    for (int i = 0; i < was; ++i) { const auto row = shownRows[i].toMap(); if (rowSection(row, done) == section) above.insert(row.value("id").toString()); }
    int at = 0;
    for (; at < rows.size(); ++at) {
        const auto row = rows[at].toMap(); const auto other = sectionOrder(rowSection(row, done));
        if (other > order || (other == order && !above.contains(row.value("id").toString()))) break;
    }
    return at;
}
// Marks the kept row as leaving where it is shown. Another opening meanwhile
// replaces it, so a row never stays collapsed.
void MailBackend::startLeaving(const QVariantMap &row, int index) {
    auto leaving = row; leaving["leaving"] = true;
    m_leavingRow = leaving; m_leavingIndex = index; m_leavingAccount = m_account;
    auto rows = m_conversations;
    for (auto &value : rows) if (value.toMap().value("id") == row.value("id")) value = leaving;
    // A row still collapsing from an earlier opening goes at once; the
    // refresh after this one puts it in its new place.
    rows.erase(std::remove_if(rows.begin(), rows.end(), [&row](const QVariant &value) {
        return value.toMap().value("leaving").toBool() && value.toMap().value("id") != row.value("id"); }), rows.end());
    if (publishConversations(std::move(rows))) emit conversationsChanged();
    m_leavingTimer.start();
}
// An explicit Done, Delay or filing that takes the open conversation out of
// its Inbox section folds its row out where it is shown, as a reviewed row
// leaves To review, before the refresh puts it in its new place. The kind
// tells the list which way it goes: done, delay, back (to To review) or filed.
bool MailBackend::foldOutMoved(const QString &id, const QString &method, const QJsonObject &params) {
    if (m_folder != u"inbox") return false;
    const auto shown = std::find_if(m_conversations.cbegin(), m_conversations.cend(),
        [&id](const QVariant &row) { return row.toMap().value("id").toString() == id; });
    if (shown == m_conversations.cend() || shown->toMap().value("leaving").toBool()) return false;
    const auto row = shown->toMap();
    const auto group = row.value("display_group").toString();
    QString kind;
    if (method == u"mail_filing") kind = QStringLiteral("filed");
    else if (!params.contains("starred") || (group != u"review" && group != u"held")) return false;
    else if (params["starred"].toBool()) kind = group == u"held" ? QString() : QStringLiteral("delay");
    else if (params["read"].toBool()) kind = QStringLiteral("done");
    else if (group == u"held") kind = QStringLiteral("back");
    if (kind.isEmpty()) return false;
    auto leaving = row; leaving["leave_kind"] = kind;
    startLeaving(leaving, int(shown - m_conversations.cbegin()));
    return true;
}
// An explicit Done, Delay or filing moves the open conversation out of the
// place it was kept in.
void MailBackend::releasePin() {
    m_navigationAnchor.clear();
    for (qsizetype i = 0; i < m_conversations.size(); ++i) if (m_conversations[i].toMap().value("id").toString() == m_selected) {
        m_navigationAnchor = {{"id", m_selected},
            {"before", i > 0 ? m_conversations[i - 1].toMap().value("id") : QVariant(QString())},
            {"after", i + 1 < m_conversations.size() ? m_conversations[i + 1].toMap().value("id") : QVariant(QString())}};
        break;
    }
    m_pinnedRow.clear(); m_pinnedIndex = -1;
}
void MailBackend::loadMore() {
    if (m_loading) return;
    if (m_nextOffset >= 0) loadConversations(true);
    if (m_folder == "sent" && m_outgoingNext.value(m_account, -1) >= 0) loadOutgoing(true);
}
void MailBackend::prefetchMore() {
    if (!m_listError.isEmpty()) return;
    QScopedValueRollback<bool> origin(m_automaticReadScope, true);
    loadMore();
}
void MailBackend::loadThrough(int count) {
    if (!m_listError.isEmpty() || m_loading) return;
    QScopedValueRollback<int> through(m_loadThrough, count);
    prefetchMore();
}

void MailBackend::selectConversation(const QString &id) {
    selectConversationInternal(id, false);
}
void MailBackend::prefetchConversation(const QString &id) {
    if (!m_connected || m_shutdown || id.isEmpty() || id == m_selected || id.startsWith("outgoing:")) return;
    const auto row = std::find_if(m_conversations.cbegin(), m_conversations.cend(), [&id](const auto &value) { return value.toMap().value("id") == id; });
    if (row == m_conversations.cend()) return;
    const auto lifecycle = lifecycleAccount(m_account).value("lifecycle").toMap().value("revision").toLongLong();
    if (const auto cached = m_readerCache.object(qMakePair(m_account, id)); cached && cached->lifecycle == lifecycle
        && cached->data.value("reader_prepared").toBool()
        && cached->data.value("revision").toLongLong() >= row->toMap().value("revision").toLongLong()) return;
    if (id == m_readerPrefetchTarget) return;
    m_readerPrefetchTarget = id;
    m_readerPrefetchFuture.cancel();
    m_readerPrefetchTimer.start();
}

QVariantMap MailBackend::retainReaderPresentation(QVariantMap data) const {
    if (data.value("id") != m_conversation.value("id")) return data;
    const auto prior = m_conversation.value("messages").toList();
    auto members = data.value("messages").toList();
    for (auto &value : members) {
        auto row = value.toMap();
        for (const auto &oldValue : prior) {
            const auto old = oldValue.toMap();
            if (row.value("id") != old.value("id") || row.value("source_version") != old.value("source_version") || row.value("text") != old.value("text")) continue;
            for (const auto key : {"reader_source", "reader_error", "reader_sections", "reader_plain_sections", "metadata"})
                if (old.contains(key)) row[key] = old.value(key);
            break;
        }
        value = row;
    }
    data["messages"] = members;
    if (m_conversation.contains("assistance_results")) data["assistance_results"] = m_conversation.value("assistance_results");
    if (m_conversation.contains("assistance_failures")) data["assistance_failures"] = m_conversation.value("assistance_failures");
    if (m_conversation.contains("assistance_settings")) data["assistance_settings"] = m_conversation.value("assistance_settings");
    data["reader_prepared"] = m_conversation.value("reader_prepared");
    return keepUnsubscribe(data);
}
// An unsubscribe answered moments ago outlives a read of the conversation
// that was already on its way; it cannot be undone, so it is never older.
QVariantMap MailBackend::keepUnsubscribe(QVariantMap data) const {
    if (data.value("id") != m_conversation.value("id")) return data;
    const auto kept = m_conversation.value("mailing_list").toMap().value("unsubscribed");
    auto list = data.value("mailing_list").toMap();
    if (kept.toMap().isEmpty() || list.isEmpty() || !list.value("unsubscribed").toMap().isEmpty()) return data;
    list["unsubscribed"] = kept; data["mailing_list"] = list;
    return data;
}

void MailBackend::prepareReader(const QString &account, const QString &id, QVariantMap data, int generation,
                               qint64 lifecycle, bool prefetch, std::function<void(QVariantMap)> ready) {
    const auto serial = m_readerLoadSerial;
    const auto current = [this, account, id, generation, lifecycle, prefetch, serial] {
        return !m_shutdown && generation == m_generation && account == m_account
            && (prefetch || serial == m_readerLoadSerial)
            && (prefetch ? id == m_readerPrefetchTarget : id == m_selected)
            && lifecycle == lifecycleAccount(account).value("lifecycle").toMap().value("revision").toLongLong();
    };
    if (!current()) return;
    auto snapshot = std::make_shared<QVariantMap>(std::move(data));
    if (const auto cached = m_readerCache.object(qMakePair(account, id)); cached && cached->lifecycle == lifecycle) {
        auto members = snapshot->value("messages").toList();
        const auto oldMembers = cached->data.value("messages").toList();
        if (!members.isEmpty() && !oldMembers.isEmpty()) {
            auto latest = members.last().toMap(); const auto old = oldMembers.last().toMap();
            if (latest.value("id") == old.value("id") && latest.value("source_version") == old.value("source_version") && latest.value("text") == old.value("text")
                && (!latest.value("source_available").toBool() || !old.value("reader_source").toMap().isEmpty())) {
                for (const auto key : {"reader_sections", "reader_plain_sections"}) if (old.contains(key)) latest[key] = old.value(key);
                members.last() = latest; (*snapshot)["messages"] = members;
            }
        }
    }
    const auto finish = [this, snapshot, current, prefetch, ready = std::move(ready)] {
        if (!current()) return;
        // Only the current foreground projection may wait behind the one active
        // formatting worker. Superseded queued snapshots are discarded.
        if (prefetch && m_readerPool.activeThreadCount()) { m_readerPrefetchTarget.clear(); return; }
        if (!prefetch) { m_readerFuture.cancel(); m_readerPool.clear(); }
        QPromise<QVariantMap> promise;
        auto future = promise.future();
        (prefetch ? m_readerPrefetchFuture : m_readerFuture) = future;
        auto watcher = new QFutureWatcher<QVariantMap>(this);
        connect(watcher, &QFutureWatcher<QVariantMap>::finished, this, [watcher, current, ready] {
            watcher->deleteLater();
            if (!watcher->isCanceled() && current()) ready(watcher->result());
        });
        watcher->setFuture(future);
        m_readerPool.start([promise = std::move(promise), snapshot]() mutable {
            promise.start();
            if (!promise.isCanceled()) {
                auto members = snapshot->value("messages").toList();
                if (!members.isEmpty()) {
                    auto latest = members.last().toMap();
                    const auto source = latest.value("reader_source").toMap();
                    // The source's text is this build's reading of the message; the
                    // stored copy may come from an older one.
                    const auto fresh = source.value("body_text").toString();
                    const auto plain = fresh.isEmpty() ? latest.value("text").toString() : fresh;
                    const auto html = source.value("html_truncated").toBool() ? QString{} : source.value("body_html").toString();
                    if (!latest.contains("reader_sections")) {
                        latest["reader_sections"] = ReplyDocument::receivedBody(html, plain.isEmpty() ? "(No text)" : plain);
                        if (!promise.isCanceled()) latest["reader_plain_sections"] = html.isEmpty() ? latest.value("reader_sections")
                            : QVariant(ReplyDocument::receivedBody({}, plain.isEmpty() ? "(No text)" : plain));
                    }
                    members.last() = latest;
                }
                (*snapshot)["messages"] = members;
                (*snapshot)["reader_prepared"] = true;
                if (!promise.isCanceled()) promise.addResult(*snapshot);
            }
            promise.finish();
        }, prefetch ? 0 : 1);
    };
    const auto summaries = [this, snapshot, account, id, current, prefetch, finish] {
        if (!current()) return;
        requestReader(account, {{"conversation_id", id}}, [this, snapshot, account, current, prefetch, finish](auto result, bool ok) {
            if (!current()) return;
            (*snapshot)["assistance_results"] = ok ? result.value("items").toArray().toVariantList() : QVariantList{};
            (*snapshot)["assistance_failures"] = ok ? result.value("failures").toArray().toVariantList() : QVariantList{};
            requestReader(account, {}, [snapshot, current, finish](auto settings, bool available) {
                if (!current()) return;
                if (available) (*snapshot)["assistance_settings"] = settings.toVariantMap();
                finish();
            }, "assist_settings_get", prefetch);
        }, "assist_results", prefetch);
    };
    const auto members = snapshot->value("messages").toList();
    const auto latest = members.isEmpty() ? QVariantMap{} : members.last().toMap();
    const auto message = latest.value("id").toString(), version = latest.value("source_version").toString();
    if (!latest.value("source_available").toBool() || version.isEmpty()) { summaries(); return; }
    const bool decrypt = isUnsealed(account, message);
    const auto key = account + '\n' + message + '\n' + version + (decrypt ? QStringLiteral("\nd") : QString());
    const auto sourceReady = [this, snapshot, account, message, version, key, lifecycle, current, summaries](const QVariantMap &source, bool ok, bool cache) {
        if (!current()) return;
        auto members = snapshot->value("messages").toList();
        auto latest = members.last().toMap();
        if (ok && source.value("account").toString() == account && source.value("id").toString() == message
            && source.value("source_version").toString() == version) {
            // A hit shares its immutable strings/maps with the reader. Converting
            // through JSON would allocate another full source and replace the hit.
            if (cache) {
                const auto bytes = QJsonDocument::fromVariant(source).toJson(QJsonDocument::Compact).size();
                m_sourceCache.insert(key, new ReaderSnapshot{source, lifecycle}, int(bytes + 128));
            }
            latest["reader_source"] = source; latest["metadata"] = source.value("metadata");
        } else latest["reader_error"] = source.value("message", "Message source is unavailable.").toString();
        members.last() = latest; (*snapshot)["messages"] = members;
        summaries();
    };
    if (const auto cached = m_sourceCache.object(key); cached && cached->lifecycle == lifecycle)
        sourceReady(cached->data, true, false);
    else requestReader(account, decrypt ? QJsonObject{{"id", message}, {"source_version", version}, {"decrypt", true}} : QJsonObject{{"id", message}, {"source_version", version}},
        [sourceReady](auto result, bool ok) { sourceReady(withoutRaw(result).toVariantMap(), ok, true); }, "message_source", prefetch);
}

void MailBackend::selectConversationInternal(const QString &id, bool review, QVariantMap clickedRow, int clickedIndex) {
    if (m_unsavedAccountBuffer) { m_afterAccountDisposition = [this, id, review, clickedRow, clickedIndex] { selectConversationInternal(id, review, clickedRow, clickedIndex); }; accountNavigationAllowed(); return; }
    if (id != m_selected || !m_activeDraft.isEmpty()) cancelPendingGoogleSend("Send cancelled by draft navigation.");
    // Capture the visible navigation intent before waiting for durable work.
    // A preceding read can move this row outside the filtered/page result while
    // its write is pending. Looking it up only after that wait loses the pin.
    // This is presentation state only: the eventual load still supplies the
    // exact fresh source snapshot used by deliberate read-on-open.
    if (review && clickedRow.isEmpty()) {
        for (qsizetype i = 0; i < m_conversations.size(); ++i) if (m_conversations[i].toMap()["id"].toString() == id) {
            clickedRow = m_conversations[i].toMap(); clickedIndex = int(i); break;
        }
    }
    if (m_draftDirty || draftBusy()) {
        m_afterDraftSave = [this, id, review, clickedRow, clickedIndex] { selectConversationInternal(id, review, clickedRow, clickedIndex); }; saveDraft(); return;
    }
    if (id != m_selected) m_navigationAnchor.clear();
    if (id != m_selected || (review && m_pinnedIndex < 0)) {
        // The row left in To review after being read moves to Done now: with
        // the refresh that follows reading the next one, or at once when the
        // next one is not being read.
        const auto rowOf = [this](const QString &target) { return std::find_if(m_conversations.cbegin(), m_conversations.cend(),
            [&target](const QVariant &row) { return row.toMap().value("id").toString() == target; }); };
        const auto previous = rowOf(m_selected), next = rowOf(id);
        const bool held = id != m_selected && previous != m_conversations.cend() && previous->toMap().value("pinned").toBool();
        const bool reads = review && next != m_conversations.cend() && next->toMap().value("unread").toBool();
        // A row kept in To review collapses out of it before it moves.
        const bool leaves = held && m_folder == u"inbox" && previous->toMap().value("display_group").toString() == u"review"
            && !previous->toMap().value("unread").toBool();
        if (leaves) startLeaving(previous->toMap(), int(previous - m_conversations.cbegin()));
        m_pinnedRow.clear(); m_pinnedIndex = -1;
        if (review) { m_pinnedRow = std::move(clickedRow); m_pinnedIndex = clickedIndex; }
        if (review) startReviewLeave(); else m_reviewLeaveTimer.stop();
        if (held && !reads && !leaves) QMetaObject::invokeMethod(this, [this] { loadConversations(false, true); }, Qt::QueuedConnection);
    }
    if (id == m_selected && m_activeDraft.isEmpty()) { if (review) loadConversation(false, true); return; }
    if (!m_attachmentQueues.value(attachmentImportKey()).isEmpty()) m_attachmentQueuePaused.insert(attachmentImportKey());
    ++m_generation; m_readerFuture.cancel(); m_readerPrefetchFuture.cancel();
    m_readerPrefetchTimer.stop(); m_readerPrefetchTarget.clear();
    dropEmptyNewDraft();
    m_selected = id; m_activeDraft.clear(); m_recipientInputs.clear(); m_conversation.clear(); m_draft.clear(); m_draftStatus.clear();
    restoreConversation(m_account, id);
    remember("selectedDraft", "");
    // A server-only thread is not reopened after a restart.
    remember("selected", id.startsWith("remote:") ? QString{} : id); remember("readerY", 0); emit conversationChanged(); emit draftChanged(); emit mailDeliveryChanged();
    loadConversation(true, review);
}

void MailBackend::reviewOpenConversation() {
    if (m_selected.isEmpty() || m_selected.startsWith("remote:") || m_selected.startsWith("outgoing:") || m_conversation.isEmpty()) return;
    loadConversation(false, true);
}

void MailBackend::startReviewLeave() {
    const auto seconds = m_preferences.value("review_leave_seconds", 10).toInt();
    if (seconds <= 0) { m_reviewLeaveTimer.stop(); return; }
    m_reviewLeaveTimer.start(seconds * 1000);
}

// The open conversation, read on opening, leaves To review for its own
// section (usually Done) while it stays open. Only once it is read: a
// read still saving is waited for, and a refused one keeps it there.
void MailBackend::leaveReview() {
    if (m_pinnedRow.isEmpty() || m_pinnedRow.value("id").toString() != m_selected || !m_connected || m_shutdown) return;
    if (m_mutatingConversation || m_readerLoadingGeneration == m_generation) { m_reviewLeaveTimer.start(500); return; }
    const auto shown = std::find_if(m_conversations.cbegin(), m_conversations.cend(), [this](const QVariant &row) {
        return row.toMap().value("id").toString() == m_selected; });
    if (shown == m_conversations.cend() || !shown->toMap().value("pinned").toBool() || shown->toMap().value("unread").toBool()) return;
    releasePin();
    // It folds out of To review first; the refresh follows the fold.
    auto leaving = shown->toMap(); leaving["leave_kind"] = QStringLiteral("reviewed");
    startLeaving(leaving, int(shown - m_conversations.cbegin()));
}

void MailBackend::loadConversation(bool loadDraft, bool reviewOnLoad) {
    if (m_selected.isEmpty()) return;
    if (m_selected.startsWith("remote:")) { loadRemoteThread(); return; }
    if (m_selected.startsWith("outgoing:")) {
        if (loadDraft) {
            const auto key=m_account+'\n'+m_selected.mid(QStringLiteral("outgoing:").size());
            if (!m_outgoingBodies.value(key).value("content_error").toString().isEmpty()) m_outgoingBodies.remove(key);
        }
        for (const auto &value : outgoingMessages()) if (value.toMap().value("id") == m_selected) loadOutgoingMessage(value.toMap());
        emit conversationChanged(); return;
    }
    const auto id = m_selected, account = m_account; const int generation = m_generation;
    // A poll or another click on the same row must not cancel preparation or
    // lose the deliberate-open receipt while its source is still being read.
    if (m_readerLoadingGeneration == generation) { m_readerReviewPending |= reviewOnLoad; return; }
    m_readerLoadingGeneration = generation; m_readerReviewPending = reviewOnLoad;
    const auto serial = ++m_readerLoadSerial;
    const auto lifecycle = lifecycleAccount(account).value("lifecycle").toMap().value("revision").toLongLong();
    requestReader(account, {{"id", id}}, [this, id, account, generation, lifecycle, serial](auto result, bool ok) {
        if (serial != m_readerLoadSerial || id != m_selected || account != m_account || generation != m_generation) return;
        if (!ok) { m_readerLoadingGeneration = -1; m_readerReviewPending = false; return; }
        prepareReader(account, id, result.toVariantMap(), generation, lifecycle, false,
            [this, id, account, lifecycle, generation](auto data) {
        const bool reviewOnLoad = m_readerReviewPending;
        m_readerLoadingGeneration = -1; m_readerReviewPending = false;
        if (m_conversation.value("revision").toLongLong() > data.value("revision").toLongLong()) return;
        data = keepUnsubscribe(data);
        cacheConversation(account, id, data, lifecycle);
        if (m_conversation != data) { m_conversation = data; emit conversationChanged(); }
        loadOutgoingThread();
        for (const auto &value : outgoingMessages()) if (value.toMap().value("conversation_id") == id) loadOutgoingMessage(value.toMap());
        if (reviewOnLoad && accountCapability(account, "mail_write")) {
            const auto members = data.value("messages").toList();
            if (std::any_of(members.cbegin(), members.cend(), [](auto m) { return m.toMap().value("unread").toBool(); })) {
                if (m_mutatingConversation) {
                    // Another change is saving. It shows read now, and is
                    // marked read once that change is confirmed, whichever
                    // conversation is open by then.
                    const bool held = std::any_of(m_heldReads.cbegin(), m_heldReads.cend(), [&](const HeldRead &read) { return read.id == id && read.account == account; });
                    if (!held) {
                        const QJsonObject read{{"read", true}, {"id", id}, {"message_ids", QJsonArray::fromVariantList(data.value("message_ids").toList())},
                            {"expected_revision", data.value("revision").toLongLong()}};
                        noteLocalMail(account, id, QStringLiteral("flag"), read);
                        showFlagChange({id}, read);
                        m_heldReads.append({account, id, read});
                    }
                    m_afterConversationMutation = [this, id, account, generation] {
                        if (id == m_selected && account == m_account && generation == m_generation) loadConversation(false, true);
                    };
                }
                else mutateConversation("flag", {{"read", true}}, false);
            }
        }
        emit ready();
        const auto selected = std::find_if(m_conversations.cbegin(), m_conversations.cend(), [&id](const auto &row) { return row.toMap().value("id") == id; });
        if (selected != m_conversations.cend() && std::next(selected) != m_conversations.cend()) prefetchConversation(std::next(selected)->toMap().value("id").toString());
        });
    });
    if (loadDraft) loadCurrentDraft();
}

void MailBackend::loadCurrentDraft() {
    if (!m_activeDraft.isEmpty()) { loadActiveDraft(); return; }
    if (m_selected.isEmpty() || m_selected.startsWith("remote:") || m_selected.startsWith("outgoing:")) return;
    const auto id = m_selected, account = m_account; const int generation = m_generation;
    request("draft_get", account, {{"conversation_id", id}}, [this, id, account, generation](auto result, bool ok) {
        if (!ok || id != m_selected || account != m_account || generation != m_generation
            || result["account"].toString() != account || result["conversation_id"].toString() != id) return;
        const bool sendChanged = mergeGoogleSendStatus(result["google_send"].toObject(), account, result["draft_id"].toString());
        const bool metadataChanged = mergeGoogleDraftStatus(result["google"].toObject(), account, result["draft_id"].toString()) || sendChanged;
        if (m_draftDirty || draftBusy() || olderDraftProjection(result)) { if (metadataChanged) emit draftChanged(); return; }
        const auto draft = mergedDraftProjection(result);
        const QString status = draft.value("discarded").toBool() ? "Draft discarded"
            : draft.value("revision").toInt() > 0 ? "Saved on this machine" : "A reply stays here until you save it";
        if (draft != m_draft || m_draftConflict || status != m_draftStatus) {
            m_draft = draft; restoreRecipientInputs(m_draft); m_draftConflict = false; m_draftStatus = status;
            emit draftChanged();
        }
        else if (metadataChanged) emit draftChanged();
    });
}

QJsonObject MailBackend::mutation() const { return {{"request_id", uuid()}}; }
void MailBackend::flag(const QString &name, bool value) {
    mutateConversation("flag", {{name, value}});
}
void MailBackend::mutateConversation(const QString &method, QJsonObject params, bool undoable) {
    // A pending send and a thread read live from the server have nothing to change here.
    if (m_selected.startsWith("outgoing:") || m_selected.startsWith("remote:")) return;
    if (m_conversation.isEmpty()) return;
    if (m_mutatingConversation) {
        // Taken while another change saves: it runs next, on the same conversation.
        const auto target = m_selected, account = m_account;
        m_queuedMailActions.append([this, target, account, method, params, undoable] {
            if (m_selected == target && m_account == account) mutateConversation(method, params, undoable);
        });
        return;
    }
    if (!accountCapability(m_account, "mail_write")) { fail("Reconnect Google with Mail access to change this conversation."); return; }
    params["request_id"] = uuid(); params["id"] = m_selected;
    params["message_ids"] = QJsonArray::fromVariantList(m_conversation["message_ids"].toList());
    params["expected_revision"] = m_conversation["revision"].toLongLong();
    const auto id = m_selected, account = m_account;
    m_mutatingConversation = true; emit mutationChanged();
    // The row shows the change, and Done, Delay or filing moves it, now: the
    // engine's reply confirms it and a refusal reloads what is stored.
    noteLocalMail(account, id, method, params);
    if (method == "flag") showFlagChange({id}, params);
    if (method == "mail_filing" || params.contains("starred")) {
        const bool folding = foldOutMoved(id, method, params);
        releasePin();
        if (!folding && m_localMail.value(account + u'\n' + id).gone && publishConversations(m_conversations)) emit conversationsChanged();
    }
    const auto undoEpoch = m_mailUndoEpoch;
    requestMailAction(method, account, params, [this, id, account, method, params, undoable, undoEpoch](auto result, bool ok) {
        confirmLocalMail(account, id, ok);
        if (ok && undoable && undoEpoch == m_mailUndoEpoch) {
            const auto token=mailUndoToken(account,result);
            if (!token.isEmpty()) offerMailUndo(mailActionLabel(method,params), {token});
        }
        finishMailMutation();
        if (!ok) cancelShutdown();
        if (ok && !m_syntheticProfile && result["delivery"].isObject()) {
            const auto key = qMakePair(account, id);
            m_mailDelivery[key] = result["delivery"].toObject().toVariantMap();
            m_mailDeliveryOrder.removeAll(key); m_mailDeliveryOrder.append(key);
            while (m_mailDeliveryOrder.size() > 128) m_mailDelivery.remove(m_mailDeliveryOrder.takeFirst());
            if (id == m_selected && account == m_account) emit mailDeliveryChanged();
        }
        if (ok && id == m_selected && account == m_account) {
            m_conversation = retainReaderPresentation(result.toVariantMap());
            cacheConversation(account, id, m_conversation, lifecycleAccount(account).value("lifecycle").toMap().value("revision").toLongLong());
            if (!m_pinnedRow.isEmpty()) {
                bool unread = false, starred = false;
                for (const auto &member : result["messages"].toArray()) { unread |= member.toObject()["unread"].toBool(); starred |= member.toObject()["starred"].toBool(); }
                m_pinnedRow["unread"] = unread; m_pinnedRow["starred"] = starred;
            }
            emit conversationChanged();
        }
        if (m_shutdown) finishShutdown();
        else {
            runAfterMailMutation();
            if (!ok) { refresh(); return; }
            // The receipt already contains the exact committed reader snapshot.
            // A mail flag/category change does not change a draft, preferences,
            // captures or combined calendars. Keep the list/count projections
            // current without rehydrating those unrelated surfaces.
            {
                QScopedValueRollback<bool> origin(m_automaticReadScope, true);
                loadAccounts();
                if (method == "set_category") loadCategories();
            }
            m_listRefreshPending = false;
            // A folding row's refresh follows its fold.
            if (!m_leavingTimer.isActive()) loadConversations(false, true);
        }
    });
}
void MailBackend::runAfterMailMutation() {
    const auto held = std::exchange(m_heldReads, {});
    const auto next = std::exchange(m_afterConversationMutation, {});
    for (const auto &read : held) {
        if (next && read.id == m_selected && read.account == m_account) {
            // Still open: it is loaded again and read by the usual path, which
            // notes the change itself.
            if (const auto change = m_localMail.find(read.account + u'\n' + read.id); change != m_localMail.end() && change->pending > 0 && --change->pending == 0)
                change->confirmed = m_listReads;
            continue;
        }
        auto params = read.params; params["request_id"] = uuid();
        requestMailAction(QStringLiteral("flag"), read.account, params, [this, read](const QJsonObject &result, bool ok) {
            confirmLocalMail(read.account, read.id, ok);
            if (m_shutdown || !m_connected) return;
            if (ok && read.id == m_selected && read.account == m_account && !m_mutatingConversation) {
                // Opened again meanwhile: the reader takes the stored state.
                m_conversation = retainReaderPresentation(result.toVariantMap());
                cacheConversation(read.account, read.id, m_conversation, lifecycleAccount(read.account).value("lifecycle").toMap().value("revision").toLongLong());
                emit conversationChanged();
            }
            { QScopedValueRollback<bool> origin(m_automaticReadScope, true); loadAccounts(); }
            if (!m_mutatingConversation && !m_leavingTimer.isActive()) loadConversations(false, true);
        });
    }
    if (next) next();
}
void MailBackend::finishMailMutation() {
    m_mutatingConversation = false; emit mutationChanged();
    // After the reply has been handled, so the next action reads its result.
    if (!m_queuedMailActions.isEmpty()) QMetaObject::invokeMethod(this, [this] {
        if (m_mutatingConversation || m_queuedMailActions.isEmpty() || m_shutdown || !m_connected) return;
        m_queuedMailActions.takeFirst()();
    }, Qt::QueuedConnection);
}
void MailBackend::showFlagChange(const QStringList &ids, const QJsonObject &params) {
    const bool read = params.contains("read"), star = params.contains("starred");
    if (!read && !star) return;
    const bool unread = read && !params["read"].toBool(), starred = star && params["starred"].toBool();
    const auto apply = [&](QVariantMap &item) {
        bool changed = false;
        if (read && item.value("unread").toBool() != unread) { item["unread"] = unread; changed = true; }
        if (star && item.value("starred").toBool() != starred) { item["starred"] = starred; changed = true; }
        return changed;
    };
    auto rows = m_conversations; bool rowsChanged = false;
    for (auto &value : rows) {
        auto row = value.toMap();
        if (ids.contains(row.value("id").toString()) && apply(row)) { value = row; rowsChanged = true; }
    }
    if (ids.contains(m_pinnedRow.value("id").toString())) apply(m_pinnedRow);
    if (rowsChanged && publishConversations(std::move(rows))) emit conversationsChanged();
    if (!ids.contains(m_selected)) return;
    auto members = m_conversation.value("messages").toList(); bool membersChanged = false;
    for (auto &value : members) {
        auto member = value.toMap();
        if (apply(member)) { value = member; membersChanged = true; }
    }
    if (membersChanged) { m_conversation["messages"] = members; emit conversationChanged(); }
}
bool MailBackend::isMailAction(const QString &method) {
    return method == "flag" || method == "set_category" || method == "mail_filing";
}
// A mail action names the exact members it was taken on and the thread
// revision they were read at. Work nobody sees, such as a local summary, a
// label rule or Gmail confirming an earlier change, also moves that revision.
// When the thread still holds exactly those members, retry once at its current
// revision; a new or removed member still refuses the action.
void MailBackend::requestMailAction(const QString &method, const QString &account, QJsonObject params, Callback callback) {
    request(method, account, params, [this, method, account, params, callback = std::move(callback)](const QJsonObject &refusal, bool ok) mutable {
        if (ok || refusal["code"].toString() != "stale_revision") { callback(refusal, ok); return; }
        const auto refuse = [this, refusal, callback] {
            fail(refusal["message"].toString("The operation failed.")); callback(refusal, false);
        };
        request("conversation", account, {{"id", params["id"]}}, [this, method, account, params, refuse, callback](const QJsonObject &current, bool loaded) mutable {
            if (!loaded || current["id"] != params["id"] || current["message_ids"].toArray() != params["message_ids"].toArray()
                || current["revision"] == params["expected_revision"]) { refuse(); return; }
            params["expected_revision"] = current["revision"]; params["request_id"] = uuid();
            request(method, account, params, [this, callback](const QJsonObject &result, bool retried) {
                if (!retried && result["code"].toString() == "stale_revision") fail(result["message"].toString("The operation failed."));
                callback(result, retried);
            });
        });
    });
}
void MailBackend::setRead(bool read) { flag("read", read); }
void MailBackend::setStarred(bool starred) { flag("starred", starred); }
void MailBackend::fileConversation(const QString &action) {
    if (m_syntheticProfile || (action != "archive" && action != "trash" && action != "restore")) return;
    mutateConversation("mail_filing", {{"action", action}});
}

QVariantList MailBackend::snapshotMailRows(const QStringList &ids) const {
    QVariantList result;
    const auto displayed = conversations();
    if (ids.size() > 200 || m_account.isEmpty()) return result;
    for (const auto &id : ids) {
        auto found = std::find_if(displayed.cbegin(), displayed.cend(), [&id](const auto &row) { return row.toMap().value("id").toString() == id && !row.toMap().value("remote").toBool(); });
        QVariantMap row;
        if (id.startsWith("outgoing:")) {
            for (const auto &value : outgoingMessages()) if (value.toMap().value("id") == id) { row=outgoingMessage(value.toMap());row["revision"]=0; }
        } else if (id == m_selected && !m_conversation.isEmpty() && m_folder != "drafts") {
            row = m_conversation;
            const auto messages = row.value("messages").toList();
            row["unread"] = std::any_of(messages.begin(), messages.end(), [](const auto &m) { return m.toMap().value("unread").toBool(); });
            row["starred"] = std::any_of(messages.begin(), messages.end(), [](const auto &m) { return m.toMap().value("starred").toBool(); });
        } else if (found != displayed.cend()) row = found->toMap();
        if (row.isEmpty()) return {};
        row["selection_account"] = m_account;
        row["selection_lifecycle"] = lifecycleAccount(m_account).value("lifecycle").toMap().value("revision");
        result.append(row);
    }
    return result;
}

void MailBackend::applyMailSelection(const QVariantList &rows, const QString &action, const QString &categoryId) {
    if (rows.isEmpty() || rows.size() > 200 || !m_connected || m_shutdown) return;
    if (m_mutatingConversation) {
        // The rows are a snapshot, so the action runs as taken once the one
        // saving now is done.
        const auto account = m_account;
        m_queuedMailActions.append([this, rows, action, categoryId, account] { if (m_account == account) applyMailSelection(rows, action, categoryId); });
        return;
    }
    if (!accountCapability(m_account, "mail_write")) { fail("Reconnect Google with Mail access to change selected mail."); return; }
    const auto lifecycle = lifecycleAccount(m_account).value("lifecycle").toMap().value("revision").toLongLong();
    QList<QJsonObject> commands;
    QSet<QString> seen;
    for (const auto &value : rows) {
        const auto row = value.toMap();
        if (row.value("is_outgoing").toBool()) { fail("Wait for Sent sync before changing this message. Open its send status to check delivery."); return; }
        const auto id = row.value("id").toString();
        if (row.value("selection_account").toString() != m_account || row.value("selection_lifecycle").toLongLong() != lifecycle
            || id.isEmpty() || seen.contains(id) || !row.contains("revision")) {
            fail("The selection changed account or is no longer valid. Select the messages again."); return;
        }
        seen.insert(id);
        QJsonObject params{{"request_id", uuid()}, {"expected_revision", row.value("revision").toLongLong()}};
        QString method;
        if (action == "discard") {
            // Drafts still tied to a Google source, read-only drafts and unresolved
            // sends are resolved from the open draft; bulk discard never bypasses that.
            if (!row.value("is_draft").toBool() || !row.value("remote_source").toMap().isEmpty()
                || row.value("read_only").toBool() || m_draftDiscardUi.contains(m_account + '\n' + id) || m_queuedSends.contains(m_account + '\n' + id)
                || (id == m_activeDraft && (draftBusy() || attachmentImportPending()))) {
                fail("Open this draft to resolve its saved content or Google state before discarding it."); return;
            }
            method = "draft_discard"; params["draft_id"] = id;
            if (id == m_draft.value("draft_id").toString()) {
                if (row.value("revision") != m_draft.value("revision")) { fail("The selected draft changed. Select it again before discarding."); return; }
                params["buffer"] = discardEditorBuffer();
            }
        } else {
            if (row.value("is_draft").toBool() || row.value("message_ids").toList().isEmpty()) { fail("Select received or sent conversations for this action."); return; }
            params["id"] = id; params["message_ids"] = QJsonArray::fromVariantList(row.value("message_ids").toList());
            method = "flag";
            if (action == "read" || action == "unread") params["read"] = action == "read";
            else if (action == "delay" || action == "undelay") params["starred"] = action == "delay";
            else if (action == "done") { params["read"] = true; params["starred"] = false; }
            else if (action == "label_add" || action == "label_remove") {
                method = "set_category"; params["category_id"] = categoryId; params["present"] = action == "label_add";
            } else if (action == "trash" || action == "restore" || action == "archive") {
                if (m_syntheticProfile) return;
                method = "mail_filing"; params["action"] = action;
            } else return;
        }
        commands.append(QJsonObject{{"method", method}, {"params", params}, {"reopen", method == "draft_discard" && id == m_activeDraft && presentation().value("replyOpen").toBool()}});
    }
    m_bulkMailUndo.clear(); m_bulkMailSelection = rows; m_bulkMailUndoEpoch=m_mailUndoEpoch;
    m_bulkMailAction=commands.isEmpty() ? QString{} : mailActionLabel(commands.first()["method"].toString(),commands.first()["params"].toObject());
    m_bulkCommands = std::move(commands); m_bulkIndex = 0; m_bulkAccount = m_account; m_bulkLifecycle = lifecycle;
    m_bulkIssuedAt = m_actionClock.elapsed(); m_bulkDiscardUndo.clear(); m_bulkDiscardTargets.clear();
    for (const auto &command : m_bulkCommands) if (command["method"] == "draft_discard") m_bulkDiscardTargets.insert(m_bulkAccount + '\n' + command["params"].toObject()["draft_id"].toString());
    // The rows themselves show the action; only a problem gets a line.
    m_mutatingConversation = true; m_mailSelectionStatus.clear();
    emit mutationChanged();
    // Every row shows its change now; each reply confirms one.
    for (const auto &command : m_bulkCommands) {
        const auto method = command["method"].toString(); const auto params = command["params"].toObject();
        if (isMailAction(method)) noteLocalMail(m_bulkAccount, params["id"].toString(), method, params);
    }
    bool shown = false;
    for (const auto &command : m_bulkCommands) {
        const auto params = command["params"].toObject();
        if (command["method"] == "flag") showFlagChange({params["id"].toString()}, params);
        else if (m_localMail.value(m_bulkAccount + u'\n' + params["id"].toString()).gone) shown = true;
    }
    // Done, Delay or filing on the open conversation alone folds its row, as the reader's buttons do.
    if (m_bulkCommands.size() == 1) {
        const auto method = m_bulkCommands.first()["method"].toString(); const auto params = m_bulkCommands.first()["params"].toObject();
        if (params["id"].toString() == m_selected && (method == "mail_filing" || params.contains("starred"))) {
            foldOutMoved(m_selected, method, params);
            releasePin();
        }
    }
    if (shown && publishConversations(m_conversations)) emit conversationsChanged();
    runMailSelection();
}

void MailBackend::runMailSelection() {
    const bool valid = !m_shutdown && m_connected && m_account == m_bulkAccount && !accountRemoved(m_bulkAccount)
        && accountCapability(m_bulkAccount, "mail_write")
        && lifecycleAccount(m_bulkAccount).value("lifecycle").toMap().value("revision").toLongLong() == m_bulkLifecycle;
    if (!valid || m_bulkIndex >= m_bulkCommands.size()) {
        // Done needs no line: the rows move and Undo is offered.
        m_mailSelectionStatus = valid ? QString() : QString::number(m_bulkIndex) + " of " + QString::number(m_bulkCommands.size())
            + " updated. Remaining actions stopped after the account or session changed.";
        // The actions not sent leave their rows as stored.
        for (qsizetype index = m_bulkIndex; index < m_bulkCommands.size(); ++index)
            m_localMail.remove(m_bulkAccount + u'\n' + m_bulkCommands[index]["params"].toObject()["id"].toString());
        m_bulkCommands.clear(); finishMailMutation(); finishBulkDiscardUndo();
        if (!m_bulkMailUndo.isEmpty() && m_bulkMailUndoEpoch == m_mailUndoEpoch) offerMailUndo(m_bulkMailAction + (m_bulkMailUndo.size()>1 ? " · "+QString::number(m_bulkMailUndo.size())+" conversations" : ""),m_bulkMailUndo,m_bulkMailSelection.size()>1 ? m_bulkMailSelection : QVariantList{});
        m_bulkMailUndo.clear();
        if (m_shutdown) finishShutdown();
        else if (m_connected) {
            runAfterMailMutation();
            loadAccounts(); loadCategories();
            // A folding row's refresh follows its fold.
            if (!m_leavingTimer.isActive()) loadConversations(false, true);
        }
        return;
    }
    const auto command = m_bulkCommands[m_bulkIndex];
    const auto params = command["params"].toObject();
    const auto account = m_bulkAccount;
    auto done = [this, account, params, command](const QJsonObject &result, bool ok) {
        if (isMailAction(command["method"].toString())) confirmLocalMail(account, params["id"].toString(), ok);
        if (!ok) {
            // The actions not sent leave their rows as stored.
            for (qsizetype index = m_bulkIndex + 1; index < m_bulkCommands.size(); ++index)
                m_localMail.remove(account + u'\n' + m_bulkCommands[index]["params"].toObject()["id"].toString());
            m_mailSelectionStatus = QString::number(m_bulkIndex) + " of " + QString::number(m_bulkCommands.size())
                + " updated. Stopped: " + result["message"].toString("selection changed or response was lost") + ". Refresh and inspect before selecting again.";
            m_bulkCommands.clear(); finishMailMutation(); finishBulkDiscardUndo();
        if (!m_bulkMailUndo.isEmpty() && m_bulkMailUndoEpoch == m_mailUndoEpoch) offerMailUndo(m_bulkMailAction + (m_bulkMailUndo.size()>1 ? " · "+QString::number(m_bulkMailUndo.size())+" conversations" : ""),m_bulkMailUndo,m_bulkMailSelection.size()>1 ? m_bulkMailSelection : QVariantList{});
        m_bulkMailUndo.clear(); cancelShutdown();
            runAfterMailMutation();
            if (m_connected) { loadAccounts(); loadCategories(); loadConversations(false, true); }
            return;
        }
        ++m_bulkIndex;
        const auto undoToken=mailUndoToken(account,result);
        if (!undoToken.isEmpty()) m_bulkMailUndo.append(undoToken);
        if (command["method"] == "draft_discard") {
            const auto token = discardUndoToken(account, result, command["reopen"].toBool());
            if (!token.isEmpty()) m_bulkDiscardUndo.append(token);
        }
        const bool currentLifecycle = lifecycleAccount(account).value("lifecycle").toMap().value("revision").toLongLong() == m_bulkLifecycle;
        const auto id = params["id"].toString();
        if (!id.isEmpty()) {
            cacheConversation(account, id, result.toVariantMap(), m_bulkLifecycle);
            const auto key = qMakePair(account, id);
            if (result["delivery"].isObject()) {
                m_mailDelivery[key] = result["delivery"].toObject().toVariantMap();
                m_mailDeliveryOrder.removeAll(key); m_mailDeliveryOrder.append(key);
                while (m_mailDeliveryOrder.size() > 128) m_mailDelivery.remove(m_mailDeliveryOrder.takeFirst());
                if (key == qMakePair(m_account, m_selected)) emit mailDeliveryChanged();
            }
            if (currentLifecycle && account == m_account && id == m_selected) {
                if (command["method"] == "mail_filing" || params.contains("starred")) releasePin();
                m_conversation = result.toVariantMap();
                if (m_pinnedRow.value("id").toString() == id) {
                    m_pinnedRow["revision"] = result["revision"].toVariant();
                    bool unread = false, starred = false;
                    for (const auto &member : result["messages"].toArray()) { unread |= member.toObject()["unread"].toBool(); starred |= member.toObject()["starred"].toBool(); }
                    m_pinnedRow["unread"] = unread; m_pinnedRow["starred"] = starred;
                }
                emit conversationChanged();
            }
        }
        runMailSelection();
    };
    if (command["method"] == "draft_discard") startDraftDiscardRequest("draft_discard", account, params, m_bulkIssuedAt, command["reopen"].toBool(), std::move(done));
    else requestMailAction(command["method"].toString(), account, params, std::move(done));
}

void MailBackend::editDraft(const QString &body) {
    if (draftLocked() || m_draft.isEmpty() || body == m_draft["body"].toString()) return;
    m_draft["body"] = body; m_draft["body_html"] = QVariant(); m_draftDirty = true; m_draftStatus = "Saving…"; emit draftChanged(); m_draftTimer.start();
}
void MailBackend::saveDraft() {
    m_draftTimer.stop();
    if (m_unsavedAccountBuffer) { m_afterDraftSave = {}; finishGoogleSendSave(false); cancelShutdown(); emit draftChanged(); return; }
    if (accountArchived()) {
        finishGoogleSendSave(false);
        if (m_draftDirty) { freezeRemovedAccountBuffer(); return; }
        // The continuation waits for the busy draft operation, whose finish
        // saves again; running it now re-enters openDraft without end.
        if (draftBusy()) return;
        if (m_afterDraftSave) { auto callback = std::move(m_afterDraftSave); m_afterDraftSave = {}; callback(); }
        if (m_shutdown) finishShutdown();
        return;
    }
    if (draftReadOnly()) {
        // Preview/open/close may share this continuation with local editors.
        // Imported source is never turned into an authored save implicitly.
        finishGoogleSendSave(false);
        m_draftDirty = false;
        if (draftBusy()) return;
        if (m_afterDraftSave) { auto callback = std::move(m_afterDraftSave); m_afterDraftSave = {}; callback(); }
        if (m_shutdown) finishShutdown();
        return;
    }
    // The import advances this exact draft's revision. Keep newer edits local
    // until its receipt, without occupying the cached-query connection.
    if (m_attachmentImports.contains(attachmentImportKey())) {
        finishGoogleSendSave(false);
        if (m_shutdown && m_draftDirty) {
            cancelShutdown(); fail("Resolve the attachment import before closing with unsaved edits.");
        }
        return;
    }
    if (draftBusy()) return;
    if (draftDiscardPending()) { m_draftStatus = "Check the pending draft action before saving."; finishGoogleSendSave(false); cancelShutdown(); emit draftChanged(); return; }
    if (draftTransferPending()) { m_draftStatus = "Check the pending account change before editing this draft."; cancelShutdown(); emit draftChanged(); return; }
    if (!m_draftDirty) {
        finishGoogleSendSave(true);
        if (m_afterDraftSave) { auto callback = std::move(m_afterDraftSave); m_afterDraftSave = {}; callback(); }
        advanceDraftAttachments();
        if (m_shutdown) finishShutdown();
        return;
    }
    if (m_draftConflict) { finishGoogleSendSave(false); m_draftStatus = "Not saved — another interface saved a newer draft. Choose which version to keep."; cancelShutdown(); emit draftChanged(); return; }
    if (!m_connected) { finishGoogleSendSave(false); m_draftStatus = "Not saved — reconnect to keep this reply"; cancelShutdown(); emit draftChanged(); return; }
    auto params = mutation(); const auto selector = draftSelector();
    for (auto it = selector.begin(); it != selector.end(); ++it) params[it.key()] = it.value();
    const auto body = m_draft["body"].toString();
    const auto html = m_draft["body_html"], attachments = m_draft.value("attachment_ids", QVariantList{});
    const auto signature = m_draft["signature_text"].toString();
    params["body"] = body; params["expected_revision"] = m_draft["revision"].toLongLong();
    params["body_html"] = QJsonValue::fromVariant(html);
    params["attachment_ids"] = QJsonValue::fromVariant(attachments);
    params["signature_text"] = signature;
    const auto pendingInputs = recipientInputs();
    params["recipient_inputs"] = QJsonObject::fromVariantMap(pendingInputs);
    // Keep the loaded source binding even after a revision rebase. Core must
    // reject a save against another client's different frozen reply source.
    if (!m_draft["source_message_id"].toString().isEmpty())
        params["source_message_id"] = m_draft["source_message_id"].toString();
    QVariantMap headers;
    for (const auto &key : {"subject", "to_recipients", "cc_recipients", "bcc_recipients"}) {
        if (m_draft.contains(key)) { headers[key] = m_draft[key]; params[key] = QJsonValue::fromVariant(m_draft[key]); }
    }
    // OpenPGP choices go only once set here or loaded; the engine keeps them otherwise.
    for (const auto &key : {"pgp_sign", "pgp_encrypt"}) {
        if (m_draft.contains(key)) { headers[key] = m_draft[key].toBool(); params[key] = m_draft[key].toBool(); }
    }
    // Like them, the quote choice goes once set here; the engine keeps it otherwise.
    if (m_draft.contains("quote_original")) { headers["quote_original"] = m_draft["quote_original"].toBool(); params["quote_original"] = m_draft["quote_original"].toBool(); }
    m_savingDraft = true;
    const auto account = m_account;
    const auto context = draftContext();
    const auto saveGeneration = ++m_draftSaveGeneration;
    request("draft_save", account, params, [this, account, context, saveGeneration, body, html, attachments, signature, headers, pendingInputs](auto result, bool ok) {
        if (saveGeneration != m_draftSaveGeneration || account != m_account || context != draftContext() || m_unsavedAccountBuffer) return;
        m_savingDraft = false;
        if (accountRemoved(account) || (!ok && result["code"] == "account_removed")) { freezeRemovedAccountBuffer(); loadAccounts(); return; }
        if (!ok) {
            finishGoogleSendSave(false);
            m_draftConflict = result["code"].toString() == "stale_revision";
            m_draftStatus = m_draftConflict ? "Not saved — another interface saved a newer draft. Your version is retained here." : "Not saved — your reply is still in the editor";
            cancelShutdown(); emit draftChanged(); return;
        }
        m_draftConflict = false;
        m_draft["revision"] = result["revision"].toVariant();
        m_draft["from_name"] = result["from_name"].toVariant();
        m_draft["identity_revision"] = result["identity_revision"].toVariant();
        if (m_draft["attachment_ids"] == attachments) m_draft["attachments"] = result["attachments"].toVariant();
        m_draftDirty = recipientInputs() != pendingInputs || m_draft["body"].toString() != body || m_draft["body_html"] != html || m_draft["attachment_ids"] != attachments || m_draft["signature_text"].toString() != signature;
        if (!m_draftDirty) m_draft["recipient_inputs"] = result["recipient_inputs"].toVariant();
        for (auto it = headers.cbegin(); it != headers.cend(); ++it) m_draftDirty = m_draftDirty || m_draft[it.key()] != it.value();
        for (const auto &key : {"draft_id", "mode", "source_message_id", "updated_at", "reply_all_available", "discarded"})
            if (result.contains(key)) m_draft[key] = result[key].toVariant();
        mergeGoogleDraftStatus(result["google"].toObject(), account, result["draft_id"].toString());
        mergeGoogleSendStatus(result["google_send"].toObject(), account, result["draft_id"].toString());
        m_draftStatus = m_draftDirty ? "Saving…" : "Saved on this machine"; emit draftChanged();
        finishGoogleSendSave(true);
        if (m_folder == "drafts") loadDraftRows(false);
        loadAccounts();
        saveDraft();
    });
}

// Only types that open in an ordinary document, picture, audio or video viewer
// are opened. Anything else, including a file with no extension or a type not
// listed, may run code, install software, change settings or show a fake
// sign-in page in a browser, so the person saves it instead, as Apple Mail and
// Outlook ask. Macro-enabled Office types are left out; a zip opens as a
// folder whose contents keep the downloaded-file mark on Windows and macOS.
bool MailBackend::opensInViewer(const QString &path, const QString &name) {
    static const QSet<QString> types{
        // Documents
        "pdf", "doc", "docx", "xls", "xlsx", "ppt", "pptx", "odt", "ods", "odp", "rtf", "pages", "numbers", "key",
        // Plain text
        "txt", "csv", "tsv", "md", "log",
        // Pictures
        "jpg", "jpeg", "png", "gif", "webp", "bmp", "tif", "tiff", "heic", "heif", "avif",
        // Audio and video
        "mp3", "m4a", "aac", "wav", "flac", "ogg", "oga", "opus", "mp4", "m4v", "mov", "webm", "mkv", "avi",
        // Archives
        "zip"};
    return types.contains(QFileInfo(path).suffix().toLower()) && types.contains(QFileInfo(name).suffix().toLower());
}

void MailBackend::openAttachment(const QString &id) {
    attachmentFile(m_account, id, [this, id](auto result, bool ok) {
        if (!ok) { if (id.startsWith(u"remote-att:")) fail(result["message"].toString("This attachment could not be read from the server.")); return; }
        const auto path = result["path"].toString();
        if (path.isEmpty()) { fail("This attachment has no complete, verified local copy (" + result["state"].toString("unavailable") + ")."); return; }
        const auto name = result["name"].toString();
        if (!opensInViewer(path, name)) {
            const auto type = QFileInfo(name).suffix().toLower();
            showActionToast("fuckMail opens only documents, pictures, audio and video. Save this " + (type.isEmpty() ? QString() : "." + type + " ")
                                + "file and open it yourself only if you trust it: it could run a program or show a fake sign-in page.",
                            "save_attachment", {{"account", m_account}, {"id", id}, {"name", name}}, 9000);
            return;
        }
        if (!QDir::isAbsolutePath(path) || !QDesktopServices::openUrl(QUrl::fromLocalFile(path))) fail("No application could open this retained attachment.");
        else showActionToast("Opening " + name + "…", {}, {}, 3500);
    });
}
QStringList MailBackend::linksInText(const QString &text) const {
    static const QRegularExpression pattern(R"((?:https?://|mailto:)[^\s<>"']+)");
    auto matches = pattern.globalMatch(text);
    QStringList urls;
    while (matches.hasNext() && urls.size() < 20) {
        auto url = matches.next().captured();
        while (url.endsWith('.') || url.endsWith(',') || url.endsWith(';')) url.chop(1);
        if (!urls.contains(url)) urls.append(url);
    }
    return urls;
}
void MailBackend::openLink(const QString &value) {
    const QUrl url(value, QUrl::StrictMode);
    if (!url.isValid() || (url.scheme() != "https" && url.scheme() != "http" && url.scheme() != "mailto")) { fail("This link type is not supported."); return; }
    if (!QDesktopServices::openUrl(url)) fail("No application could open this link.");
}
QString MailBackend::calendarCoverageText(const QJsonObject &coverage) const {
    if (coverage["state"] == "display_zone_required") return QString("Choose a display time zone in Calendar settings");
    if (!m_syntheticProfile && coverage["selected_calendars"].toInt() == 0)
        return QString("No Google calendars connected");
    const QString suffix = coverage["state"] == "restricted" ? "some calendars are unavailable"
        : coverage["complete"].toBool() ? (m_syntheticProfile ? "cached fixture data" : "cached calendar data") : "incomplete cached data";
    return QString("%1 selected calendars · %2").arg(coverage["selected_calendars"].toInt()).arg(suffix);
}
void MailBackend::publishCalendarWindow(const QJsonObject &result, const QString &from, int days) {
    const QTimeZone zone(result["time_zone"].toString().toUtf8());
    m_events = calendarPresentation(result["events"].toArray(), QDate::fromString(from, Qt::ISODate), days, zone);
    presentCalendarWeek(result["events"].toArray(), zone);
    m_calendarReady = true; m_calendarCoverage = calendarCoverageText(result["coverage"].toObject());
}
QVariantList MailBackend::timelinePanels() const {
    QVariantList panels;
    const auto center = QDate::fromString(m_timelineDate, Qt::ISODate);
    for (int offset = -1; offset <= 1; ++offset) {
        const auto date = center.addDays(offset).toString(Qt::ISODate);
        panels.append(QVariantMap{{"date", date},
            {"events", offset == 0 ? todayEvents() : visibleCalendarEvents(movedCalendarRows(m_timelineDayEvents.value(date).toList(), date, 1), true, true, DeclinedRows::Preference)},
            {"ready", offset == 0 ? m_timelineReady : m_timelineDayEvents.contains(date)}});
    }
    return panels;
}
// Day, Week and Month size their header band by the busiest all-day day of
// the anchor's week, so switching views never moves the hour axis. Day view
// presents one day, so the week is laid out separately from the same source.
void MailBackend::presentCalendarWeek(const QJsonArray &events, const QTimeZone &zone) {
    QJsonArray allDay;
    for (const auto &event : events) if (event.toObject()["all_day"].toBool()) allDay.append(event);
    m_calendarWeekAllDay = calendarPresentation(allDay, QDate::fromString(calendarRangeStart("week", m_calendarDate), Qt::ISODate), 7, zone);
}
int MailBackend::calendarBandRows() const {
    int counts[7] = {};
    for (const auto &value : visibleCalendarEvents(movedCalendarRows(m_calendarWeekAllDay, calendarRangeStart("week", m_calendarDate), 7), false, true, DeclinedRows::Preference)) {
        const auto row = value.toMap();
        if (!row.value("all_day").toBool()) continue;
        const int first = row.value("day_index").toInt(), span = std::max(1, row.value("span_days").toInt());
        for (int day = std::max(0, first); day < std::min(7, first + span); ++day) ++counts[day];
    }
    return *std::max_element(std::begin(counts), std::end(counts));
}
MailBackend::CalendarWindow MailBackend::calendarWindow(const QString &from, int days) const {
    const QJsonObject params{{"from", from}, {"to", QDate::fromString(from, Qt::ISODate).addDays(days).toString(Qt::ISODate)},
        {"calendars", calendarQuerySelection()}};
    return {from, days, params, QString::fromUtf8(QJsonDocument(params).toJson(QJsonDocument::Compact)) + "/"
        + m_preferences.value("calendar_display_time_zone").toString()};
}
// Day, week and month views all read their month's six-week grid, so moving
// between them, or within the month, needs no engine read.
MailBackend::CalendarWindow MailBackend::calendarBaseWindow(const QString &date) const {
    if (m_calendarView == "agenda") return calendarWindow(calendarRangeStart("agenda", date), 42);
    return calendarWindow(calendarRangeStart("month", date), 42);
}
// A scrolled month straddles two months, whose windows are usually both cached.
QList<MailBackend::CalendarWindow> MailBackend::calendarSourceWindows() const {
    if (!calendarScrolled()) return {calendarBaseWindow(m_calendarDate)};
    const auto first = QDate::fromString(calendarFrom(), Qt::ISODate), end = first.addDays(calendarMonthRows() * 7);
    QList<CalendarWindow> windows;
    for (QDate month(first.year(), first.month(), 1);; month = month.addMonths(1)) {
        windows.append(calendarBaseWindow(month.toString(Qt::ISODate)));
        if (QDate::fromString(windows.last().from, Qt::ISODate).addDays(windows.last().days) >= end) return windows;
    }
}
namespace {
// A window over the engine's occurrence budget cannot stand in for a narrower range.
bool calendarWindowLimited(const QJsonObject &result) {
    return result["limited"].toBool() || result["coverage"].toObject()["projection_limited"].toBool();
}
// Neighbouring month windows overlap; an occurrence in both is kept once.
QJsonArray mergedCalendarEvents(const QList<QJsonObject> &windows) {
    if (windows.size() == 1) return windows.first()["events"].toArray();
    QJsonArray merged;
    QSet<QByteArray> seen;
    for (const auto &window : windows) for (const auto &value : window["events"].toArray()) {
        const auto event = value.toObject();
        const auto key = QJsonDocument(QJsonArray{event["account"], event["calendar_id"], event["id"], event["occurrence_key"]}).toJson(QJsonDocument::Compact);
        if (!seen.contains(key)) { seen.insert(key); merged.append(value); }
    }
    return merged;
}
}
void MailBackend::setCalendarStatus(bool ready, const QString &coverage) {
    if (ready == m_calendarReady && coverage == m_calendarCoverage) return;
    m_calendarReady = ready; m_calendarCoverage = coverage; emit calendarStatusChanged();
}
void MailBackend::storeCalendarWindow(const QString &key, const QJsonObject &result) {
    m_calendarWindowOrder.removeAll(key); m_calendarWindowOrder.append(key);
    m_calendarWindows.insert(key, result);
    while (m_calendarWindowOrder.size() > 8) m_calendarWindows.remove(m_calendarWindowOrder.takeFirst());
}
QVariantList MailBackend::calendarDayEvents(const QString &date) const {
    const auto day = QDate::fromString(date, Qt::ISODate);
    if (!day.isValid()) return {};
    for (auto it = m_calendarWindows.cbegin(); it != m_calendarWindows.cend(); ++it) {
        const auto &result = it.value();
        const auto from = QDate::fromString(result["from"].toString(), Qt::ISODate);
        const auto to = QDate::fromString(result["to"].toString(), Qt::ISODate);
        // Only a whole window read for the current selection and zone.
        if (calendarWindowLimited(result) || !from.isValid() || day < from || day >= to
            || it.key() != calendarWindow(from.toString(Qt::ISODate), int(from.daysTo(to))).key) continue;
        return visibleCalendarEvents(movedCalendarRows(calendarPresentation(result["events"].toArray(), day, 1, QTimeZone(result["time_zone"].toString().toUtf8())), date, 1));
    }
    return {};
}
bool MailBackend::publishCachedCalendar() {
    const auto exact = calendarWindow(calendarFrom(), calendarDays());
    // The exact range's own read is shown even when incomplete; wider windows only when whole.
    auto source = m_calendarWindows.constFind(exact.key);
    auto sourceKey = exact.key;
    QList<QJsonObject> parts;
    if (source == m_calendarWindows.cend() || (*source)["limited"].toBool()) {
        QStringList keys;
        for (const auto &window : calendarSourceWindows()) {
            source = m_calendarWindows.constFind(window.key);
            if (source == m_calendarWindows.cend() || calendarWindowLimited(*source)) return false;
            keys.append(window.key); parts.append(*source);
        }
        sourceKey = keys.join('+');
    } else parts.append(*source);
    // The anchor's week sizes the header band, so it is part of what is shown.
    const auto display = QString::number(m_calendarCacheEpoch) + '#' + sourceKey + '#' + calendarRangeStart("week", m_calendarDate) + '#' + exact.key;
    if (display != m_calendarDisplayKey) {
        const QTimeZone zone(parts.first()["time_zone"].toString().toUtf8());
        const auto events = mergedCalendarEvents(parts);
        m_events = calendarPresentation(events, QDate::fromString(exact.from, Qt::ISODate), exact.days, zone);
        presentCalendarWeek(events, zone);
        m_calendarDisplayKey = display;
    }
    // Of several windows, an incomplete one speaks for the range.
    const auto partial = std::find_if(parts.cbegin(), parts.cend(), [](const auto &part) { return !part["coverage"].toObject()["complete"].toBool(); });
    setCalendarStatus(m_connected, m_connected ? calendarCoverageText((partial == parts.cend() ? parts.first() : *partial)["coverage"].toObject())
                                               : QStringLiteral("Cached calendar is stale — reconnect to refresh"));
    return true;
}
void MailBackend::requestCalendarWindow(const CalendarWindow &window) {
    if (!m_connected || m_calendarWindowRequests.contains(window.key)) return;
    m_calendarWindowRequests.insert(window.key);
    const auto epoch = m_calendarCacheEpoch; const auto key = window.key;
    // Window reads never raise the global error; the callback reports displayed failures.
    QScopedValueRollback<bool> quiet(m_quietCalendarRead, true);
    request("calendar_combined", {}, window.params, [this, epoch, key](auto result, bool ok) {
        if (epoch != m_calendarCacheEpoch) return;
        m_calendarWindowRequests.remove(key);
        const auto code = result["code"].toString();
        if (!ok && code == "limit_exceeded") storeCalendarWindow(key, {{"limited", true}});
        else if (ok) storeCalendarWindow(key, result);
        const auto exact = calendarWindow(calendarFrom(), calendarDays());
        const auto sources = calendarSourceWindows();
        if (key != exact.key && std::none_of(sources.cbegin(), sources.cend(), [&](const auto &source) { return source.key == key; })) return;
        const auto before = m_calendarDisplayKey;
        if (publishCachedCalendar()) { if (m_calendarDisplayKey != before) emit eventsChanged(); return; }
        // A scrolled month shows once every window under it has arrived.
        if (ok && !calendarWindowLimited(result)) {
            bool waiting = false;
            for (const auto &source : sources) if (!m_calendarWindows.contains(source.key)) { requestCalendarWindow(source); waiting = true; }
            if (waiting) return;
        }
        // An over-budget month falls back to exactly the visible range.
        if ((ok || code == "limit_exceeded") && key != exact.key) { requestCalendarWindow(exact); return; }
        if (code == "permission_denied" || code == "not_found" || code == "scope_mismatch") {
            m_events.clear(); m_calendarWeekAllDay.clear(); m_calendarDisplayKey.clear(); emit eventsChanged();
        }
        setCalendarStatus(false, (m_events.isEmpty() ? "Calendar unavailable: " : "Cached calendar is stale: ") + result["message"].toString());
        // Open event details re-check readiness on the window signal.
        emit eventsChanged();
        fail(result["message"].toString("The operation failed."));
    });
}
// Reads the month windows under the visible range, or exactly that range when
// one of them is over budget. While weeks scroll past, that exact read waits.
void MailBackend::requestVisibleCalendar() {
    const auto sources = calendarSourceWindows();
    const bool limited = std::any_of(sources.cbegin(), sources.cend(), [this](const auto &source) {
        const auto cached = m_calendarWindows.constFind(source.key);
        return cached != m_calendarWindows.cend() && calendarWindowLimited(*cached);
    });
    if (limited) {
        if (!m_calendarScrollTimer.isActive()) requestCalendarWindow(calendarWindow(calendarFrom(), calendarDays()));
        return;
    }
    for (const auto &source : sources) if (!m_calendarWindows.contains(source.key)) requestCalendarWindow(source);
}
void MailBackend::showCalendarRange() {
    ++m_calendarGeneration;
    m_weekStart = calendarFrom();
    if (!publishCachedCalendar()) {
        // Earlier rows belong to another range and cannot be drawn at this one's positions.
        m_events.clear(); m_calendarWeekAllDay.clear(); m_calendarDisplayKey.clear();
        setCalendarStatus(false, m_connected ? QStringLiteral("Loading calendars…") : QStringLiteral("Calendar is waiting for the local engine"));
        requestVisibleCalendar();
    }
    emit eventsChanged();
    m_calendarPrefetchTimer.start();
}
// Neighbouring months load while Calendar is open and the connection is idle,
// so the next move is already local and never queues ahead of user work.
void MailBackend::prefetchCalendarWindows() {
    if (!m_connected || m_shutdown || !m_calendarMailActivityActive || m_calendarView == "agenda") return;
    if (!m_pending.isEmpty()) { m_calendarPrefetchTimer.start(); return; }
    // Neighbours of an over-budget month would exceed it too.
    const auto current = m_calendarWindows.constFind(calendarBaseWindow(m_calendarDate).key);
    if (current != m_calendarWindows.cend() && calendarWindowLimited(*current)) return;
    const auto date = QDate::fromString(m_calendarDate, Qt::ISODate);
    for (int offset : {0, 1, -1}) {
        const auto window = calendarBaseWindow(date.addMonths(offset).toString(Qt::ISODate));
        if (!m_calendarWindows.contains(window.key)) requestCalendarWindow(window);
    }
}
void MailBackend::loadCalendar() {
    ++m_calendarCacheEpoch; ++m_calendarGeneration;
    m_calendarWindows.clear(); m_calendarWindowOrder.clear(); m_calendarWindowRequests.clear();
    m_weekStart = calendarFrom();
    const auto exact = calendarWindow(calendarFrom(), calendarDays());
    // Keep rows for this same range visible until the refreshed read replaces them.
    const bool current = !m_calendarDisplayKey.isEmpty() && m_calendarDisplayKey.endsWith('#' + exact.key);
    if (!current) { m_events.clear(); m_calendarWeekAllDay.clear(); emit eventsChanged(); }
    m_calendarDisplayKey = current ? QStringLiteral("stale#") + exact.key : QString{};
    const bool snapshot = current && m_calendarReady;
    if (!m_connected) {
        setCalendarStatus(false, snapshot ? QStringLiteral("Cached calendar is stale — reconnect to refresh") : QStringLiteral("Calendar is waiting for the local engine"));
    } else {
        setCalendarStatus(snapshot, snapshot ? QStringLiteral("Refreshing cached calendar…") : QStringLiteral("Loading calendars…"));
        requestVisibleCalendar();
        m_calendarPrefetchTimer.start();
    }
    loadTimeline(true);
}
void MailBackend::loadTimeline(bool force) {
    const auto timeline = m_timelineDate;
    const auto selection = calendarQuerySelection();
    const auto timelineDay = QDate::fromString(timeline, Qt::ISODate);
    const QJsonObject params{{"from", timelineDay.addDays(-1).toString(Qt::ISODate)}, {"to", timelineDay.addDays(2).toString(Qt::ISODate)}, {"calendars", selection}};
    const auto displayZone = m_preferences.value("calendar_display_time_zone").toString();
    const auto context = QString::fromUtf8(QJsonDocument(QJsonArray{selection}).toJson(QJsonDocument::Compact)) + "/" + displayZone;
    if (context != m_timelineCacheContext) { m_timelineCacheContext = context; m_timelineDayEvents.clear(); force = true; }
    const auto scope = QString::fromUtf8(QJsonDocument(params).toJson(QJsonDocument::Compact)) + "/" + displayZone;
    bool changed = false;
    if (scope != m_timelineScope) {
        m_timelineScope = scope; force = true; changed = true;
        m_todayEvents = m_timelineDayEvents.value(timeline).toList();
        m_timelineReady = m_timelineDayEvents.contains(timeline);
        for (const auto &date : m_timelineDayEvents.keys())
            if (qAbs(timelineDay.daysTo(QDate::fromString(date, Qt::ISODate))) > 1) m_timelineDayEvents.remove(date);
    }
    // The same timeline window with unchanged data needs no read.
    if (!force) { if (changed) emit timelineChanged(); return; }
    const bool snapshot = m_timelineReady;
    const int generation = ++m_timelineGeneration;
    if (!m_connected) {
        m_timelineCoverage = snapshot ? "Cached timeline is stale — reconnect to refresh" : "Timeline is waiting for the local engine";
        m_timelineReady = false; emit timelineChanged(); return;
    }
    m_timelineCoverage = snapshot ? "Refreshing cached timeline…" : "Loading timeline…";
    emit timelineChanged();
    request("calendar_combined", {}, params, [this, timeline, generation, snapshot](auto result, bool ok) {
        if (generation != m_timelineGeneration || timeline != m_timelineDate) return;
        if (!ok) {
            m_timelineReady = false;
            const auto code = result["code"].toString();
            if (!snapshot || code == "permission_denied" || code == "not_found" || code == "scope_mismatch") {
                m_todayEvents.clear(); m_timelineDayEvents.clear();
            }
            m_timelineCoverage = (m_todayEvents.isEmpty() ? "Timeline unavailable: " : "Cached timeline is stale: ") + result["message"].toString();
            emit timelineChanged(); return;
        }
        m_timelineDayEvents.clear();
        const auto day = QDate::fromString(timeline, Qt::ISODate);
        const auto zone = QTimeZone(result["time_zone"].toString().toUtf8());
        for (int offset = -1; offset <= 1; ++offset)
            m_timelineDayEvents[day.addDays(offset).toString(Qt::ISODate)] = calendarPresentation(result["events"].toArray(), day.addDays(offset), 1, zone);
        m_todayEvents = m_timelineDayEvents.value(timeline).toList();
        m_timelineReady = true; m_timelineCoverage = calendarCoverageText(result["coverage"].toObject()); emit timelineChanged();
    });
}
void MailBackend::moveWeek(int delta) {
    m_calendarView = "week"; m_calendarDate = QDate::fromString(m_calendarDate, Qt::ISODate).addDays(delta * 7).toString(Qt::ISODate);
    showCalendarRange();
}
void MailBackend::showFixtureWeek() {
    m_calendarView = "week"; m_calendarDate = m_fixtureToday; showCalendarRange();
}
void MailBackend::refresh() { m_listRefreshPending = false; refreshState(true, true); }
void MailBackend::refreshFromStatus(const QJsonObject &status) {
    const auto diagnostics = status.toVariantMap();
    if (diagnostics != m_diagnostics) { m_diagnostics = diagnostics; emit diagnosticsChanged(); }
    const auto revision = status["revision"].toInteger();
    const bool changed = revision != m_revision;
    const auto calendarRevision = status["calendar_generation"].toInteger(-1);
    const bool calendarChanged = calendarRevision < 0 || calendarRevision != m_calendarRevision;
    const auto mailRevision = status["mail_generation"].toInteger(-1);
    if (mailRevision < 0 ? changed : mailRevision != m_mailRevision) m_listRefreshPending = true;

    const auto generations = status["ui_generations"].toObject();
    bool scoped = !generations["epoch"].toString().isEmpty();
    for (const auto *key : {"accounts", "categories", "reader", "drafts", "captures"})
        scoped &= generations[key].isDouble() && generations[key].toInteger(-1) >= 0;
    const auto areaChanged = [&](const char *key) {
        return generations["epoch"] != m_uiGenerations["epoch"] || generations[key] != m_uiGenerations[key];
    };
    const bool draftsChanged = scoped && areaChanged("drafts");
    if (draftsChanged && (m_folder == "drafts" || m_folder == "sent")) m_listRefreshPending = true;

    // Preserve deferred list invalidations while typing, loading or browsing
    // older pages. A later poll delivers them even with unchanged counters.
    const bool editing = m_queryActivity.isValid() && m_queryActivity.elapsed() < 500;
    const bool refreshList = m_listRefreshPending && !m_loading && !m_searchTimer.isActive() && !editing && !m_browsingOlder;
    if (refreshList) m_listRefreshPending = false;
    if (calendarChanged) { QScopedValueRollback<bool> origin(m_automaticReadScope, true); loadCalendarSources(); }
    if (!scoped) {
        // Older engines and incomplete status replies retain the full refresh.
        if (changed) refreshState(refreshList, calendarChanged, true);
        else {
            if (refreshList) { QScopedValueRollback<bool> origin(m_automaticReadScope, true); loadConversations(false, true); }
            if (calendarChanged) loadCalendar();
        }
        m_uiGenerations = {};
    } else {
        const bool deferReader = areaChanged("reader") && m_readerLoadingGeneration == m_generation;
        {
            QScopedValueRollback<bool> origin(m_automaticReadScope, true);
            if (areaChanged("accounts")) loadAccounts();
            const auto savedRevision = status["preferences_revision"];
            if (!m_initialPreferencesLoaded || !savedRevision.isDouble() || savedRevision.toInteger() != m_preferencesRevision) loadPreferences();
            if (areaChanged("categories")) loadCategories();
            if (refreshList) loadConversations(false, true);
            const bool refreshDraft = draftsChanged && (!m_syntheticProfile || (!m_draftDirty && !draftBusy()));
            if (areaChanged("reader") && !deferReader) {
                loadConversation(refreshDraft);
                if (m_selected.isEmpty() && refreshDraft) loadCurrentDraft();
            } else if (draftsChanged) {
                if (refreshDraft) loadCurrentDraft();
                // Delivery belongs to the draft, but its preview appears in the
                // reader. Keep it fresh without re-preparing received messages.
                loadOutgoingThread();
                if (m_selected.startsWith("outgoing:")) loadConversation(refreshDraft);
            }
            if (draftsChanged) m_draftChipsTimer.start();
            if (areaChanged("captures")) loadCaptures();
        }
        if (calendarChanged) loadCalendar();
        m_uiGenerations = generations;
        if (deferReader) m_uiGenerations.remove("reader");
    }
    m_revision = revision;
    m_calendarRevision = calendarRevision;
    m_mailRevision = mailRevision;
}
void MailBackend::refreshState(bool refreshList, bool refreshCalendar, bool automatic) {
    {
        QScopedValueRollback<bool> origin(m_automaticReadScope, automatic);
        // Polling reloads preferences only after another client saved them.
        const auto savedRevision = m_diagnostics.value("preferences_revision");
        const bool preferencesCurrent = automatic && m_initialPreferencesLoaded && savedRevision.isValid()
            && savedRevision.toLongLong() == m_preferencesRevision;
        loadAccounts(); if (!preferencesCurrent) loadPreferences(); loadCategories();
    }
    if (refreshList) { QScopedValueRollback<bool> origin(m_automaticReadScope, automatic); loadConversations(false, true); }
    {
        QScopedValueRollback<bool> origin(m_automaticReadScope, automatic);
        const bool refreshDraft = !m_syntheticProfile || (!m_draftDirty && !draftBusy());
        loadConversation(refreshDraft);
        if (m_selected.isEmpty() && !m_activeDraft.isEmpty() && refreshDraft) loadActiveDraft();
    }
    if (refreshCalendar) { QScopedValueRollback<bool> origin(m_automaticReadScope, automatic); loadCalendar(); }
    {
        QScopedValueRollback<bool> origin(m_automaticReadScope, automatic);
        loadCaptures();
    }
}

void MailBackend::remember(const QString &key, const QVariant &value) {
    if (m_account.isEmpty()) return;
    auto view = m_views.value(m_account).toMap();
    if (view.value(key) == value) return;
    view[key] = value; m_views[m_account] = view;
    if (accountArchived() || m_unsavedAccountBuffer) return;
    m_viewPending[m_account][key] = value;
    m_viewDirty.insert(m_account); m_viewTimer.start();
}
void MailBackend::saveView(const QString &account) {
    if (accountRemoved(account)) { m_viewDirty.remove(account); m_viewPending.remove(account); return; }
    if (!m_connected || account.isEmpty() || m_viewSaving.contains(account) || !m_viewDirty.contains(account)) return;
    m_viewDirty.remove(account); m_viewSaving.insert(account);
    const auto submitted = m_viewPending.value(account);
    auto params = mutation(); params["view"] = QJsonObject::fromVariantMap(m_views.value(account).toMap()); params["expected_revision"] = m_viewRevisions.value(account);
    request("view_save", account, params, [this, account, submitted](auto result, bool ok) {
        m_viewSaving.remove(account);
        if (accountRemoved(account)) { m_viewDirty.remove(account); m_viewPending.remove(account); if (m_shutdown) finishShutdown(); return; }
        if (ok) {
            m_viewRevisions[account] = result["revision"].toInteger();
            auto &pending = m_viewPending[account];
            for (auto it = submitted.cbegin(); it != submitted.cend(); ++it)
                if (pending.value(it.key()) == it.value()) pending.remove(it.key());
            if (!pending.isEmpty()) m_viewDirty.insert(account);
        } else if (result["code"].toString() == "stale_revision") {
            // Another interface saved this view first: merge the unsaved keys
            // over its latest version and save again without an error.
            m_viewDirty.insert(account); m_viewSaving.insert(account);
            request("view_get", account, {}, [this, account](auto latest, bool loaded) {
                m_viewSaving.remove(account);
                if (!loaded) {
                    cancelShutdown();
                    fail("The current mail view was not saved. Your changes remain here. Reconnect if needed, then close again to retry.");
                    if (m_shutdown) finishShutdown();
                    return;
                }
                auto view = latest["view"].toObject().toVariantMap();
                const auto pending = m_viewPending.value(account);
                for (auto it = pending.cbegin(); it != pending.cend(); ++it) view[it.key()] = it.value();
                m_viewRevisions[account] = latest["revision"].toInteger(); m_views[account] = view;
                // Closing keeps the positions just submitted instead of re-applying them.
                if (account == m_account && !m_shutdown) emit presentationChanged();
                saveView(account);
                if (m_shutdown) finishShutdown();
            });
        } else if (const auto key = result["details"].toObject()["view_key"].toString(); result["code"].toString() == "not_found" && !key.isEmpty()) {
            // The saved thread, message or draft is gone, usually removed by
            // sync. Forget only that reference; the rest of the view still saves.
            auto view = m_views.value(account).toMap();
            const bool held = view.remove(key) > 0;
            m_views[account] = view; m_viewPending[account].remove(key);
            m_viewDirty.insert(account);
            if (held) saveView(account);
            else { cancelShutdown(); fail(result["message"].toString()); }
        } else {
            m_viewDirty.insert(account); cancelShutdown();
            fail("The current mail view was not saved. Your changes remain here. Reconnect if needed, then close again to retry.");
        }
        if (ok && m_viewDirty.contains(account)) saveView(account);
        if (m_shutdown) finishShutdown();
    });
}
void MailBackend::cancelShutdown() {
    if (!m_shutdown) return;
    m_shutdown = false;
    if (m_connected) m_pollTimer.start();
    if (m_resumeSearch) { m_resumeSearch = false; m_searchTimer.start(); }
}
void MailBackend::shutdown() {
    if (m_shutdown) return;
    if (!m_attachmentQueues.isEmpty()) { fail("Finish or skip the waiting attachments before closing. File selections remain in their original drafts."); return; }
    if (m_unsavedAccountBuffer) { m_afterAccountDisposition = [this] { shutdown(); }; accountNavigationAllowed(); return; }
    for (const auto &pending : m_draftDiscardUi) if (!pending.active) { fail("Check the pending draft action before closing. Its original request is kept here."); return; }
    cancelPendingGoogleSend("Send cancelled before closing.");
    cancelQueuedSends("Pending sends cancelled before closing. Drafts are saved.");
    cancelQueuedCalendarDeletions();
    m_shutdown = true; m_resumeSearch = m_searchTimer.isActive(); m_searchTimer.stop(); m_viewTimer.stop();
    // The poll timer still enforces request timeouts while closing; its status
    // query is suppressed by m_shutdown. A failed save keeps the app usable.
    if (!m_connected) {
        // Nothing can be saved without the engine. An unsaved reply asks once
        // while the engine reconnects; the view and settings are let go, so
        // closing always works.
        if (m_draftDirty && !m_closeUnsaved) {
            m_closeUnsaved = true; cancelShutdown();
            if (m_socket.state() == QLocalSocket::UnconnectedState && !m_connectTimer.isActive()) start();
            fail("Your reply isn't saved yet. Wait for the local engine to reconnect, or close again to quit without it.");
            return;
        }
        m_connectTimer.stop(); m_pollTimer.stop(); m_viewDirty.clear(); m_preferencesPending.clear();
        m_shutdownEmitted = true; m_socket.abort(); emit shutdownReady(); return;
    }
    for (const auto &account : m_viewDirty.values()) saveView(account);
    cancelGoogleOperations();
    savePreferences(); saveDraft(); finishShutdown();
}
void MailBackend::finishShutdown() {
    if (!m_shutdown || m_shutdownEmitted || m_draftDirty || draftBusy() || !m_draftDiscardUi.isEmpty() || m_preferencesSaving || !m_preferencesPending.isEmpty() || (m_connected && !m_navigationPending.isEmpty()) || m_calendarWrites || m_accountWrites || m_mutatingConversation || !m_viewSaving.isEmpty() || !m_viewDirty.isEmpty()) return;
    m_shutdownEmitted = true;
    m_pollTimer.stop();
    m_socket.disconnectFromServer(); emit shutdownReady();
}

QString MailBackend::assistanceRequest(const QString &method, const QVariantMap &params, const QString &account) {
    const QString ticket = QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (!method.startsWith("assist_")) return {};
    // Queue dispatch so even immediate refusal reaches QML after it stores the ticket.
    QTimer::singleShot(0, this, [this, method, params, account, ticket] {
        request(method, account, QJsonObject::fromVariantMap(params), [this, ticket, method, account](auto result, bool ok) {
            emit assistanceReply(ticket, method, result.toVariantMap(), ok);
            if (ok && method == "assist_settings_save") request("assist_watch", {}, {}, [](auto, bool) {});
            if (ok && (method == "assist_correct" || method == "assist_accept") && account == m_account) {
                loadConversation(false, false); loadConversations(false, true);
            }
        });
    });
    return ticket;
}

QString MailBackend::labelRequest(const QString &method, const QVariantMap &params, const QString &account) {
    if (!QStringList{"label_catalog","label_create","label_describe","label_remove","label_auto_read","label_auto_spam","google_labels_sync","google_labels_sync_status","google_labels_sync_cancel"}.contains(method)) return {};
    const auto ticket=QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto values=QJsonObject::fromVariantMap(params);
    if(method!="label_catalog"&&!method.endsWith("_status")&&!method.endsWith("_cancel")) {
        if(!values.contains("request_id")) values["request_id"]=ticket;
        if(method=="label_create"&&!values.contains("id")) values["id"]="label-"+values["request_id"].toString();
    }
    QTimer::singleShot(0,this,[this,method,values,account,ticket]{
        request(method,account,values,[this,method,values,account,ticket](auto result,bool ok){
            emit labelReply(ticket,method,result.toVariantMap(),ok);
            if(ok&&(method=="label_create"||method=="label_describe"||method=="label_remove"||method=="label_auto_read"||method=="label_auto_spam"||(method.startsWith("google_labels_sync")&&result["state"].toString()=="complete"))) {
                if(account==m_account&&method=="label_remove"&&values["id"].toString()==m_category) setCategory({});
                refresh();
            }
        });
    });
    return ticket;
}

QString MailBackend::requestMessageSource(const QString &id, const QString &version, bool withRaw) {
    // QML can briefly retain the preceding account's member while accountChanged
    // propagates. Never attach that obsolete source request to the new account.
    const auto members = m_conversation.value("messages").toList();
    if (std::none_of(members.cbegin(), members.cend(), [&](const auto &value) {
        const auto member = value.toMap();
        return member.value("id").toString() == id && member.value("source_version").toString() == version;
    })) return {};
    const auto ticket = QUuid::createUuid().toString(QUuid::WithoutBraces), account = m_account;
    const auto lifecycle = lifecycleAccount(account).value("lifecycle").toMap().value("revision").toLongLong();
    const bool decrypt = isUnsealed(account, id);
    const auto key = account + '\n' + id + '\n' + version + (decrypt ? QStringLiteral("\nd") : QString());
    // A reload of the thread, such as a draft opening, must not cancel or
    // drop the request: the reply is matched to its message by id and
    // version, so only the account is checked.
    QTimer::singleShot(0, this, [this, ticket, account, id, version, key, lifecycle, withRaw, decrypt] {
        if (account != m_account) return;
        // The cache holds sources without raw text, so a raw request always reads.
        if (auto cached = m_sourceCache.object(key); !withRaw && cached && cached->lifecycle == lifecycle) {
            emit messageSourceReady(ticket, cached->data, true); return;
        }
        QJsonObject params{{"id",id},{"source_version",version}};
        if (decrypt) params["decrypt"] = true;
        request("message_source", account, params, [this, ticket, account, key, lifecycle, withRaw](auto result, bool ok) {
            const auto prepared = withoutRaw(result);
            if (ok && lifecycle == lifecycleAccount(account).value("lifecycle").toMap().value("revision").toLongLong()) {
                const auto bytes = QJsonDocument(prepared).toJson(QJsonDocument::Compact).size();
                m_sourceCache.insert(key, new ReaderSnapshot{prepared.toVariantMap(), lifecycle}, int(bytes + 128));
            }
            if (account == m_account) emit messageSourceReady(ticket, (withRaw ? result : prepared).toVariantMap(), ok);
        }, true);
    });
    return ticket;
}
void MailBackend::setUnsealed(const QString &id, bool unsealed) {
    const auto key = m_account + '\n' + id;
    if (id.isEmpty() || m_unsealed.contains(key) == unsealed) return;
    if (unsealed) m_unsealed.insert(key); else m_unsealed.remove(key);
    emit unsealedChanged();
}
QString MailBackend::requestMessageInvite(const QString &id, const QString &version) {
    if (id.isEmpty() || version.isEmpty() || !m_connected) return {};
    const auto ticket = QUuid::createUuid().toString(QUuid::WithoutBraces), account = m_account;
    QTimer::singleShot(0, this, [this, ticket, account, id, version] {
        if (account != m_account) return;
        request("message_invite", account, {{"id", id}, {"source_version", version}}, [this, ticket, account](auto result, bool ok) {
            if (account == m_account) emit messageInviteReady(ticket, result.toVariantMap(), ok);
        });
    });
    return ticket;
}
QString MailBackend::receivedHtml(const QString &html) const { return ReplyDocument::limitedHtml(html, true); }
QVariantList MailBackend::receivedBody(const QString &html,const QString &plain) const {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(html.toUtf8()); hash.addData(QByteArrayView("\0", 1)); hash.addData(plain.toUtf8());
    const auto key = hash.result();
    if (const auto cached = m_bodyCache.object(key)) return *cached;
    auto rows = ReplyDocument::receivedBody(html, plain);
    const auto bytes = QJsonDocument(QJsonArray::fromVariantList(rows)).toJson(QJsonDocument::Compact).size();
    if (bytes <= maxFrame) m_bodyCache.insert(key, new QVariantList(rows), int(bytes + 256));
    return rows;
}
QVariantList MailBackend::historyBody(const QString &plain, const QStringList &added) const { return ReceivedBody::historySections(plain, added); }
QStringList MailBackend::quoteAdditions(const QString &full, const QStringList &originals) const { return ReceivedBody::quoteAdditions(full, originals); }
// The bundled Geist Mono first; elsewhere (tests that load no fonts) the
// platform's fixed-pitch font.
QString MailBackend::fixedFontFamily() const {
    const auto families = QFontDatabase::families();
    if (families.contains("Geist Mono", Qt::CaseInsensitive)) return "Geist Mono";
    const auto system = QFontDatabase::systemFont(QFontDatabase::FixedFont).family();
    if (families.contains(system, Qt::CaseInsensitive)) return system;
    for (const auto candidate : {"Cascadia Mono", "SF Mono", "Menlo", "Consolas", "DejaVu Sans Mono", "Liberation Mono", "Courier New"})
        if (families.contains(candidate, Qt::CaseInsensitive)) return candidate;
    for (const auto &family : families) if (QFontDatabase::isFixedPitch(family)) return family;
    return "Geist";
}
void MailBackend::copyText(const QString &text) { QGuiApplication::clipboard()->setText(text); }
