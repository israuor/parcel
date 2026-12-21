#pragma once

#include <QByteArray>
#include <QString>
#include <QUrl>

#include "cainiao.h"

// Tracking for iHerb parcels without Claude: the JSON behind iHerb's public
// tracking page (secure.iherb.com/tr/carrierTracking), which follows iHerb's
// carriers, such as Exelot, that Cainiao doesn't know. Like Cainiao's, it is
// not an official API: an answer of another shape is reported, not guessed at.
namespace IHerb {

// iHerb's tracking page for a parcel, as its emails link to it.
QUrl page(const QString &order, const QString &number, const QString &country = "IL");

// The JSON to ask for, from that page's address. Tests pass their own base,
// such as a file:// folder holding iherb-<number>.json.
QUrl url(const QUrl &page, const QString &base = {});

Cainiao::Result parse(const QByteArray &body);

} // namespace IHerb
