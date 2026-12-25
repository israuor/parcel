#include "cainiao.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUrlQuery>

namespace {

// Carriers' own scans arrive as "[IL,City,District 1234567] text": the
// bracket holds the place.
void splitPlace(QString *text, QString *place) {
    static const QRegularExpression bracket(QStringLiteral("^\\s*\\[([^\\]]*)\\]\\s*"));
    const auto match = bracket.match(*text);
    if (!match.hasMatch())
        return;
    const QStringList parts = match.captured(1).split(',', Qt::SkipEmptyParts);
    if (place->isEmpty() && parts.size() >= 2)
        *place = parts[1].trimmed();
    else if (place->isEmpty() && !parts.isEmpty())
        *place = parts[0].trimmed();
    text->remove(0, match.capturedLength());
}

QString eventText(const QJsonObject &event, QString *place) {
    QString standard = event.value("standerdDesc").toString().trimmed();
    QString desc = event.value("desc").toString().trimmed();
    // "Carrier update" says nothing by itself; the carrier's text does.
    QString text = (standard.isEmpty() || standard == "Carrier update") ? desc : standard;
    splitPlace(&text, place);
    if (place->isEmpty()) {
        QString unused = desc;
        splitPlace(&unused, place);
    }
    return text.simplified();
}

QString statusOf(const QString &status, const QJsonObject &latest, const QString &latestText) {
    const QString code = latest.value("actionCode").toString();
    const QString s = status.toUpper();
    if (s == "DELIVERED" || s == "SIGNIN" || code == "GTMS_SIGNED")
        return "delivered";
    static const QStringList troubles{"FAIL", "RETURN", "EXCEPTION", "REJECT", "LOST", "DAMAGE"};
    for (const QString &bad : troubles)
        if (s.contains(bad) || code.contains(bad))
            return "problem";
    static const QRegularExpression pickup(QStringLiteral("available for (pick-?up|collection)|awaiting.*pick-?up|ready for (pick-?up|collection)"),
                                           QRegularExpression::CaseInsensitiveOption);
    if (code == "GTMS_STA_SIGNED" || code == "GSTA_INFORM_BUYER" || s.contains("WAIT4PICKUP") || pickup.match(latestText).hasMatch())
        return "pickup";
    return "transit";
}

} // namespace

QUrl Cainiao::url(const QString &number, const QString &base) {
    if (!base.isEmpty())
        return QUrl(base + "/" + QUrl::toPercentEncoding(number) + ".json");
    QUrl url("https://global.cainiao.com/global/detail.json");
    QUrlQuery query;
    query.addQueryItem("mailNos", number);
    query.addQueryItem("lang", "en-US");
    url.setQuery(query);
    return url;
}

Cainiao::Result Cainiao::parse(const QByteArray &body) {
    Result result;
    const QJsonObject root = QJsonDocument::fromJson(body).object();
    const QJsonArray modules = root.value("module").toArray();
    if (!root.value("success").toBool() || modules.isEmpty() || !modules.first().isObject())
        return result;
    result.valid = true;

    const QJsonObject module = modules.first().toObject();
    QString newer = module.value("copyRealMailNo").toString();
    if (newer.isEmpty())
        newer = module.value("realMailNo").toString().section(':', -1);
    newer = newer.trimmed().toUpper();
    static const QRegularExpression plain(QStringLiteral("^[A-Z0-9]{6,40}$"));
    if (plain.match(newer).hasMatch() && newer != module.value("mailNo").toString().trimmed().toUpper())
        result.latest = newer;
    const QJsonArray details = module.value("detailList").toArray();
    if (details.isEmpty())
        return result;
    result.found = true;

    // Newest first, as Cainiao sends them, and as the window shows them.
    QJsonArray events;
    for (const auto &value : details) {
        if (events.size() == 15)
            break;
        const QJsonObject event = value.toObject();
        QString place;
        const QString text = eventText(event, &place);
        if (text.isEmpty())
            continue;
        QJsonObject out{{"time", event.value("timeStr").toString().left(16)}, {"text", text}};
        if (!place.isEmpty())
            out.insert("place", place);
        events.append(out);
    }

    const QJsonObject latest = details.first().toObject();
    QString unused;
    const QString latestText = eventText(latest, &unused);
    result.fields.insert("status", statusOf(module.value("status").toString(), latest, latestText));
    result.fields.insert("summary", latestText);
    result.fields.insert("events", events);
    result.fields.insert("tracker", "cainiao");
    return result;
}
