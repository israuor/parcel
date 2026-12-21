#include "iherb.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QUrlQuery>

namespace {

// Status codes iHerb's carriers report, where the comment doesn't say.
QString textOf(const QJsonObject &step) {
    const QString comments = step.value("Comments").toString().simplified();
    if (!comments.isEmpty())
        return comments;
    static const QHash<QString, QString> codes{{"PU", "Picked up by the carrier"}, {"D", "Delivered"},
                                               {"RP", "Ready for pickup"}, {"IT", "In transit"}};
    return codes.value(step.value("StatusCode").toString());
}

QString statusOf(const QString &code, const QString &text) {
    if (code == "D")
        return "delivered";
    if (code == "RP" || text.contains("pickup", Qt::CaseInsensitive) || text.contains("pick up", Qt::CaseInsensitive))
        return "pickup";
    static const QStringList troubles{"RTS", "EX", "FAIL", "RET", "LOST", "DMG"};
    for (const QString &bad : troubles)
        if (code.startsWith(bad))
            return "problem";
    return "transit";
}

} // namespace

QUrl IHerb::page(const QString &order, const QString &number, const QString &country) {
    QUrl url("https://secure.iherb.com/tr/carrierTracking");
    QUrlQuery query;
    query.addQueryItem("orderNumber", order);
    query.addQueryItem("trackingNumber", number);
    query.addQueryItem("countryCode", country.isEmpty() ? QStringLiteral("IL") : country);
    url.setQuery(query);
    return url;
}

QUrl IHerb::url(const QUrl &page, const QString &base) {
    const QUrlQuery query(page);
    const QString number = query.queryItemValue("trackingNumber");
    if (!base.isEmpty())
        return QUrl(base + "/iherb-" + QUrl::toPercentEncoding(number) + ".json");
    // The page's own script asks this, with its query as a path segment.
    return QUrl(QStringLiteral("https://secure.iherb.com/tr/carrierTracking/TrApi/GetTrackingInfo/orderNumber=%1&trackingNumber=%2&countryCode=%3")
                    .arg(query.queryItemValue("orderNumber"), QString::fromLatin1(QUrl::toPercentEncoding(number)),
                         query.queryItemValue("countryCode")));
}

Cainiao::Result IHerb::parse(const QByteArray &body) {
    Cainiao::Result result;
    const QJsonObject root = QJsonDocument::fromJson(body).object();
    const QJsonObject progress = root.value("trackingProgress").toObject();
    if (!root.value("isSuccess").toBool() || progress.isEmpty())
        return result;
    result.valid = true;

    QJsonArray steps;
    if (progress.value("currentStep").isObject())
        steps.append(progress.value("currentStep"));
    for (const auto &step : progress.value("trackingHistory").toArray())
        steps.append(step);

    // Newest first, as the window shows them.
    QJsonArray events;
    for (const auto &value : steps) {
        if (events.size() == 15)
            break;
        const QJsonObject step = value.toObject();
        const QString text = textOf(step);
        if (text.isEmpty())
            continue;
        QJsonObject event{{"time", step.value("StatusTimestamp").toString().left(16).replace('T', ' ')}, {"text", text}};
        const QJsonObject location = step.value("Location").toObject();
        const QString place = location.value("City").toString().trimmed().isEmpty() ? location.value("Country").toString().trimmed()
                                                                                     : location.value("City").toString().trimmed();
        if (!place.isEmpty())
            event.insert("place", place);
        events.append(event);
    }
    if (events.isEmpty())
        return result;
    result.found = true;

    const QJsonObject latest = steps.first().toObject();
    const QString latestText = events.first().toObject().value("text").toString();
    result.fields.insert("status", statusOf(progress.value("currentStatus").toString(latest.value("StatusCode").toString()), latestText));
    result.fields.insert("summary", latestText);
    result.fields.insert("events", events);
    result.fields.insert("tracker", "iherb");
    return result;
}
