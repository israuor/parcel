#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QUrl>

// Tracking without Claude: the JSON behind Cainiao's public tracking page
// (global.cainiao.com), which covers AliExpress parcels and many postal
// numbers. It is not an official API, so whatever it answers is checked, and
// an answer it doesn't recognize is reported rather than guessed at.
namespace Cainiao {

// The address to ask about one number. Tests pass their own base, such as a
// file:// folder holding <number>.json.
QUrl url(const QString &number, const QString &base = {});

struct Result {
    bool valid = false;  // the answer had the shape we know
    bool found = false;  // Cainiao has events for the number
    bool blocked = false; // a CAPTCHA page came instead of an answer
    QJsonObject fields;  // status, summary, events, carrier: for Store::update
    // A newer number the package now travels under ("Latest Tracking
    // Number"), when Cainiao names one other than the number asked about.
    QString latest;
};

Result parse(const QByteArray &body);

} // namespace Cainiao
