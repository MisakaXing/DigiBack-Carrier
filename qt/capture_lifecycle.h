#pragma once

#include <QElapsedTimer>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUuid>

// Web telemetry only. A worker finishing for a superseded capture cannot
// advance the current capture or restore a result from a previous context.
class CaptureLifecycle {
public:
    quint64 begin() {
        activeId = ++lastId;
        phase = "receiving";
        result = {};
        ++revision;
        return activeId;
    }

    void advance(quint64 id, const QString &next) {
        if (!isActive(id) || phase == next) return;
        phase = next;
        ++revision;
    }

    void saved(quint64 id, const QString &kind) {
        if (phase == "saving" && (kind == "jpeg" || kind == "raw"))
            finish(id, "saved", {}, kind);
    }

    void failed(quint64 id, const QString &detail) { finish(id, "failed", detail); }
    void cancelled(quint64 id, const QString &detail) { finish(id, "cancelled", detail); }

    void discard(quint64 id) {
        if (isActive(id)) reset();
    }

    void reset() {
        if (!activeId && result.isEmpty()) return;
        activeId = 0;
        result = {};
        ++revision;
    }

    QJsonObject snapshot() const {
        auto terminal = result;
        if (!terminal.isEmpty()) terminal["age_ms"] = double(finished.elapsed());
        return {{"epoch", epoch}, {"revision", QString::number(revision)},
                {"active", activeId ? QJsonValue(QJsonObject{{"id", QString::number(activeId)}, {"phase", phase}})
                                    : QJsonValue(QJsonValue::Null)},
                {"result", terminal.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(terminal)}};
    }

private:
    bool isActive(quint64 id) const { return id && id == activeId; }

    void finish(quint64 id, const QString &outcome, QString detail, const QString &kind = {}) {
        if (!isActive(id)) return;
        static const QRegularExpression paths(
            R"re((?<![\p{L}\p{N}_])(?:[A-Za-z]:[/\\]|[/\\]{1,2}|\.{1,2}/)[^\s/"'<>\\][^\r\n"'<>，。；（）]*)re");
        static const QRegularExpression controls(R"re([\p{Cc}\p{Cf}])re");
        detail.replace(paths, "〔路径已隐藏〕");
        detail.replace(controls, " ");
        result = {{"id", QString::number(id)}, {"revision", QString::number(++revision)},
                  {"outcome", outcome}, {"phase", phase}, {"detail", detail.simplified().left(360)},
                  {"kind", kind.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(kind)}};
        activeId = 0;
        finished.start();
    }

    const QString epoch = QUuid::createUuid().toString(QUuid::WithoutBraces);
    quint64 lastId = 0;
    quint64 activeId = 0;
    quint64 revision = 0;
    QString phase;
    QJsonObject result;
    QElapsedTimer finished;
};
