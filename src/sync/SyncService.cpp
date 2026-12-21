#include "sync/SyncService.h"

#include "gmail/GmailClient.h"
#include "gmail/GmailQuery.h"
#include "state/StateDatabase.h"

#include <QDateTime>
#include <QNetworkAccessManager>
#include <QSet>

namespace {
constexpr int kPageSize = 100;
constexpr int kMaxPages = 1000;
constexpr qint64 kOverlapSeconds = 24 * 60 * 60;

QString labelFilterError(const MessageSummary &message, bool includeUpdates)
{
    if (!message.labelIds.isEmpty()) {
        if (!message.labelIds.contains(QStringLiteral("INBOX"))) {
            return QStringLiteral("not in inbox");
        }
        if (message.labelIds.contains(QStringLiteral("SPAM"))) {
            return QStringLiteral("spam");
        }
        if (message.labelIds.contains(QStringLiteral("TRASH"))) {
            return QStringLiteral("trash");
        }
    }

    static const QStringList excludedCategories = {
        QStringLiteral("CATEGORY_PROMOTIONS"),
        QStringLiteral("CATEGORY_SOCIAL"),
        QStringLiteral("CATEGORY_FORUMS"),
    };
    for (const QString &label : excludedCategories) {
        if (message.labelIds.contains(label)) {
            return QStringLiteral("excluded category");
        }
    }
    if (!includeUpdates && message.labelIds.contains(QStringLiteral("CATEGORY_UPDATES"))) {
        return QStringLiteral("updates disabled");
    }
    return QString();
}
} // namespace

struct SyncService::Job
{
    enum class Stage
    {
        History,
        Listing,
        Metadata,
        AwaitingProfile,
    };

    SyncAccountRequest request;
    GmailClient *client = nullptr;
    // History is tried first for accounts past their baseline; Listing handles
    // baselines and the fallback when a history cursor aged out.
    Stage stage = Stage::Listing;
    bool baseline = false;
    qint64 startedAt = 0;
    qint64 lastSyncEpoch = 0;
    // Cursor this sync started from; the stored cursor is only advanced to
    // strictly newer values.
    qint64 historyStartId = 0;
    qint64 newestHistoryId = 0;
    QString pageToken;
    QSet<QString> seenPageTokens;
    QStringList candidates;
    qint64 position = 0;
    int added = 0;
    QList<MessageSummary> fetchedMessages;
    int metadataIndex = 0;
    int pagesFetched = 0;
};

SyncService::SyncService(StateDatabase *state, QNetworkAccessManager *network,
                         QObject *parent)
    : QObject(parent)
    , m_state(state)
    , m_network(network)
    , m_apiBaseUrl(QStringLiteral("https://gmail.googleapis.com/gmail/v1"))
{
    qRegisterMetaType<QList<MessageSummary>>("QList<MessageSummary>");
    qRegisterMetaType<SyncResult>("SyncResult");
}

SyncService::~SyncService()
{
    for (Job *job : std::as_const(m_jobs)) {
        delete job->client;
        delete job;
    }
    m_jobs.clear();
}

void SyncService::setApiBaseUrl(const QUrl &baseUrl)
{
    m_apiBaseUrl = baseUrl;
}

void SyncService::cancelAccount(const QString &accountId)
{
    if (auto *job = m_jobs.take(accountId)) {
        m_state->clearStaged(accountId);
        job->client->disconnect(this);
        job->client->cancel();
        job->client->deleteLater();
        delete job;
        emit syncCancelled(accountId);
    }
}

bool SyncService::isSyncing(const QString &accountId) const
{
    return m_jobs.contains(accountId);
}

bool SyncService::syncAccount(const SyncAccountRequest &request, QString *error)
{
    if (request.accountId.isEmpty() || request.email.isEmpty()) {
        if (error) {
            *error = QStringLiteral("Account ID and email are required.");
        }
        return false;
    }
    if (request.accessToken.isEmpty()) {
        if (error) {
            *error = QStringLiteral("No access token is available for this account.");
        }
        return false;
    }
    if (!m_state || !m_state->isOpen()) {
        if (error) {
            *error = QStringLiteral("State database is not open.");
        }
        return false;
    }
    if (m_jobs.contains(request.accountId)) {
        if (error) {
            *error = QStringLiteral("A sync is already running for this account.");
        }
        return false;
    }

    QString databaseError;
    if (!m_state->ensureAccount(request.accountId, request.email, &databaseError)) {
        if (error) {
            *error = databaseError;
        }
        return false;
    }

    AccountState state;
    if (!m_state->accountState(request.accountId, &state, &databaseError)) {
        if (error) {
            *error = databaseError;
        }
        return false;
    }

    const qint64 now = QDateTime::currentSecsSinceEpoch();
    if (!m_state->clearStaged(request.accountId, &databaseError)
        || !m_state->markSyncAttempt(request.accountId, now, &databaseError)) {
        if (error) {
            *error = databaseError;
        }
        return false;
    }

    auto *job = new Job;
    job->request = request;
    job->baseline = !state.baselineDone;
    job->lastSyncEpoch = state.lastSyncEpoch;
    job->startedAt = now;
    // Incremental history is only attempted for completed baselines that have
    // a stored cursor; everything else falls back to the listing flow.
    job->historyStartId = job->baseline ? 0 : state.historyId;
    job->stage = job->historyStartId > 0 ? Job::Stage::History : Job::Stage::Listing;
    job->client = new GmailClient(m_network, this);
    job->client->setAccessToken(request.accessToken);
    job->client->setApiBaseUrl(m_apiBaseUrl);

    connect(job->client, &GmailClient::historyPageReady, this,
            [this, job](const GmailHistoryPage &page) { handleHistoryPage(job, page); });
    connect(job->client, &GmailClient::profileReady, this,
            [this, job](const QString &email, qint64 historyId) {
                handleProfileReady(job, email, historyId);
            });
    connect(job->client, &GmailClient::listPageReady, this,
            [this, job](const GmailListPage &page) { handleListPage(job, page); });
    connect(job->client, &GmailClient::messageReady, this,
            [this, job](const MessageSummary &message) { handleMetadata(job, message); });
    connect(job->client, &GmailClient::requestFailed, this,
            [this, job](const GmailError &requestError) {
                if (job->stage == Job::Stage::Metadata) {
                    handleMetadataError(job, requestError);
                } else if (job->stage == Job::Stage::History) {
                    handleHistoryError(job, requestError);
                } else if (job->stage == Job::Stage::AwaitingProfile) {
                    // A missing profile still permits an overlapping listing.
                    // Respect throttling and credentials failures immediately.
                    if (requestError.kind == GmailErrorKind::NotFound
                        || requestError.kind == GmailErrorKind::InvalidResponse)
                        requestNextListPage(job);
                    else
                        handleListError(job, requestError);
                } else {
                    handleListError(job, requestError);
                }
            });

    m_jobs.insert(request.accountId, job);
    if (job->stage == Job::Stage::History) {
        requestNextHistoryPage(job);
    } else {
        startListing(job);
    }
    return true;
}

void SyncService::requestNextHistoryPage(Job *job)
{
    if (!m_jobs.contains(job->request.accountId)
        || m_jobs.value(job->request.accountId) != job) {
        return;
    }

    job->stage = Job::Stage::History;
    job->client->listHistory(job->historyStartId, 500, job->pageToken);
}

void SyncService::handleHistoryPage(Job *job, const GmailHistoryPage &page)
{
    if (!m_jobs.contains(job->request.accountId)
        || m_jobs.value(job->request.accountId) != job) {
        return;
    }

    job->pagesFetched++;
    if (page.historyId < job->historyStartId) {
        failJob(job, GmailErrorKind::InvalidResponse, QStringLiteral("Gmail cursor regressed."));
        return;
    }
    // Only the last page can authorize advancing the stored cursor.
    job->newestHistoryId = page.historyId;
    QString error;
    if (!m_state->stageUnseen(job->request.accountId, page.added, &error)) {
        failJob(job, GmailErrorKind::Internal, error);
        return;
    }

    if (!page.nextPageToken.isEmpty()) {
        if (job->pagesFetched >= kMaxPages
            || job->seenPageTokens.contains(page.nextPageToken)) {
            failJob(job, GmailErrorKind::InvalidResponse,
                    QStringLiteral("Gmail history pagination did not terminate."));
            return;
        }
        job->seenPageTokens.insert(page.nextPageToken);
        job->pageToken = page.nextPageToken;
        requestNextHistoryPage(job);
        return;
    }

    continueAfterListing(job);
}

void SyncService::handleHistoryError(Job *job, const GmailError &error)
{
    if (error.kind == GmailErrorKind::NotFound) {
        // An expired cursor can fail on a later page. Discard the partial feed.
        QString databaseError;
        if (!m_state->clearStaged(job->request.accountId, &databaseError)) {
            failJob(job, GmailErrorKind::Internal, databaseError);
            return;
        }
        job->pagesFetched = 0;
        job->historyStartId = 0;
        job->newestHistoryId = 0;
        // Listing pagination starts from its own token space.
        job->pageToken.clear();
        job->seenPageTokens.clear();
        startListing(job);
        return;
    }
    failJob(job, error.kind, error.message, error.retryAfterSeconds);
}

void SyncService::requestNextListPage(Job *job)
{
    if (!m_jobs.contains(job->request.accountId)
        || m_jobs.value(job->request.accountId) != job) {
        return;
    }

    job->stage = Job::Stage::Listing;
    QDate afterDate;
    if (!job->baseline && job->lastSyncEpoch > 0) {
        afterDate = QDateTime::fromSecsSinceEpoch(job->lastSyncEpoch - kOverlapSeconds).date();
    }
    job->client->listMessages(
        buildGmailQuery(job->request.includeUpdates, afterDate), kPageSize, job->pageToken);
}

void SyncService::handleListPage(Job *job, const GmailListPage &page)
{
    if (!m_jobs.contains(job->request.accountId)
        || m_jobs.value(job->request.accountId) != job) {
        return;
    }

    job->pagesFetched++;
    QString error;
    if (!m_state->stageUnseen(job->request.accountId, page.messages, &error)) {
        failJob(job, GmailErrorKind::Internal, error);
        return;
    }

    if (!page.nextPageToken.isEmpty()) {
        if (job->pagesFetched >= kMaxPages
            || job->seenPageTokens.contains(page.nextPageToken)) {
            failJob(job, GmailErrorKind::InvalidResponse,
                    QStringLiteral("Gmail pagination did not terminate."));
            return;
        }
        job->seenPageTokens.insert(page.nextPageToken);
        job->pageToken = page.nextPageToken;
        requestNextListPage(job);
        return;
    }

    continueAfterListing(job);
}

void SyncService::startListing(Job *job)
{
    // Anchor BEFORE page one. Arrivals during pagination will still appear
    // in the next history delta, even if the listing did not include them.
    job->stage = Job::Stage::AwaitingProfile;
    job->client->fetchProfile();
}

void SyncService::handleProfileReady(Job *job, const QString &, qint64 historyId)
{
    job->newestHistoryId = qMax<qint64>(0, historyId);
    requestNextListPage(job);
}

void SyncService::continueAfterListing(Job *job)
{
    QString error;
    if (!job->baseline && !m_state->nextStaged(job->request.accountId, &job->position,
                                              &job->candidates, &error)) {
        failJob(job, GmailErrorKind::Internal, error);
        return;
    }
    if (job->candidates.isEmpty()) {
        finishSync(job);
        return;
    }
    beginMetadataPhase(job);
}

void SyncService::handleListError(Job *job, const GmailError &error)
{
    failJob(job, error.kind, error.message, error.retryAfterSeconds);
}

void SyncService::beginMetadataPhase(Job *job)
{
    job->stage = Job::Stage::Metadata;
    job->metadataIndex = 0;
    job->fetchedMessages.clear();
    requestNextMetadata(job);
}

void SyncService::requestNextMetadata(Job *job)
{
    if (!m_jobs.contains(job->request.accountId)
        || m_jobs.value(job->request.accountId) != job) {
        return;
    }
    if (job->metadataIndex >= job->candidates.size()) {
        finalizeMetadata(job);
        return;
    }
    job->client->fetchMessage(job->candidates.at(job->metadataIndex));
}

void SyncService::handleMetadata(Job *job, const MessageSummary &message)
{
    if (!m_jobs.contains(job->request.accountId)
        || m_jobs.value(job->request.accountId) != job) {
        return;
    }

    if (message.id != job->candidates.at(job->metadataIndex)) {
        failJob(job, GmailErrorKind::InvalidResponse, QStringLiteral("Unexpected Gmail message ID."));
        return;
    }
    // The Gmail list query already filters, but re-check labels from the fetched
    // message so a concurrently archived/categorized message cannot notify.
    const QString filterReason = labelFilterError(message, job->request.includeUpdates);
    if (filterReason.isEmpty()) {
        job->fetchedMessages.append(message);
    }

    job->metadataIndex++;
    requestNextMetadata(job);
}

void SyncService::handleMetadataError(Job *job, const GmailError &error)
{
    if (error.kind == GmailErrorKind::NotFound) {
        // The message disappeared between listing and metadata fetch.
        job->metadataIndex++;
        requestNextMetadata(job);
        return;
    }
    failJob(job, error.kind, error.message, error.retryAfterSeconds);
}

void SyncService::finalizeMetadata(Job *job)
{
    const auto id = job->request.accountId;
    const auto now = job->startedAt;
    QList<MessageSummary> inserted;
    QString error;
    if (!job->fetchedMessages.isEmpty()
        && !m_state->recordMessages(id, job->fetchedMessages, now, &inserted, &error)) {
        failJob(job, GmailErrorKind::Internal, error);
        return;
    }
    job->added += inserted.size();
    if (!inserted.isEmpty()) {
        emit newMessages(id, inserted);
        if (m_jobs.value(id) != job)
            return;
    }
    continueAfterListing(job);
}

void SyncService::finishSync(Job *job)
{
    const auto id = job->request.accountId;
    const auto now = job->startedAt;
    QString error;
    const bool completed = job->baseline
        ? m_state->commitStagedBaseline(id, now, job->newestHistoryId, &error)
        : m_state->markSyncSuccess(id, now, &error);
    if (!completed || (!job->baseline && job->newestHistoryId != job->historyStartId
        && !m_state->setAccountHistoryId(id, job->newestHistoryId, &error))) {
        failJob(job, GmailErrorKind::Internal, error);
        return;
    }
    SyncResult result;
    result.accountId = id;
    result.success = true;
    result.baseline = job->baseline;
    result.newMessageCount = job->added;
    result.pagesFetched = job->pagesFetched;
    completeJob(job, result);
}

void SyncService::failJob(Job *job, GmailErrorKind kind, const QString &message,
                          int retryAfterSeconds)
{
    if (!m_jobs.contains(job->request.accountId)
        || m_jobs.value(job->request.accountId) != job) {
        return;
    }

    QString databaseError;
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    if (!m_state->markSyncError(job->request.accountId, now, message, &databaseError)) {
        // Keep the original error; the status is still visible in the result.
    }

    SyncResult result;
    result.accountId = job->request.accountId;
    result.success = false;
    result.baseline = job->baseline;
    result.pagesFetched = job->pagesFetched;
    result.retryAfterSeconds = retryAfterSeconds;
    result.errorKind = kind;
    result.error = message;
    completeJob(job, result);
}

void SyncService::completeJob(Job *job, SyncResult result)
{
    const QString accountId = job->request.accountId;
    if (!m_jobs.contains(accountId) || m_jobs.value(accountId) != job) {
        return;
    }
    m_state->clearStaged(accountId);
    m_jobs.remove(accountId);
    job->client->deleteLater();
    delete job;

    emit syncFinished(result);
}
