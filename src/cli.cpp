#include "cli.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "store.h"

namespace {

const char *usage =
    "Usage: parcel [open]\n"
    "       parcel list [--json]\n"
    "       parcel add <number> [--name TEXT] [--source manual|aliexpress|amazon] [--order ID]\n"
    "       parcel update <number> [--status pending|transit|pickup|delivered|problem]\n"
    "                     [--summary TEXT] [--carrier TEXT] [--eta TEXT] [--name TEXT]\n"
    "                     [--events JSON-ARRAY]\n"
    "       parcel archive <number>\n"
    "       parcel unarchive <number>\n"
    "       parcel remove <number>\n"
    "       parcel removed [--json]   numbers and orders the user removed\n"
    "Data: $PARCEL_DATA, or ~/.local/share/parcel/parcels.json\n";

// The value after each --option, and the words that aren't options.
struct Parsed {
    QStringList words;
    QMap<QString, QString> options;
    QString error;
};

Parsed parse(const QStringList &arguments, const QStringList &known) {
    Parsed p;
    for (int i = 0; i < arguments.size(); ++i) {
        const QString &a = arguments[i];
        if (a == "--json") {
            p.options.insert("json", "1");
        } else if (a.startsWith("--")) {
            const QString key = a.mid(2);
            if (!known.contains(key)) {
                p.error = "unknown option " + a;
                return p;
            }
            if (i + 1 >= arguments.size()) {
                p.error = a + " needs a value";
                return p;
            }
            p.options.insert(key, arguments[++i]);
        } else {
            p.words << a;
        }
    }
    return p;
}

} // namespace

bool Cli::wantsWindow(const QStringList &arguments) {
    return arguments.isEmpty() || arguments.first() == "open";
}

int Cli::run(const QStringList &arguments, QTextStream &out, QTextStream &err) {
    if (wantsWindow(arguments))
        return -1;
    const QString command = arguments.first();
    if (command == "--help" || command == "-h" || command == "help") {
        out << usage;
        return 0;
    }
    if (command == "--version") {
        out << "parcel 0.1.0\n";
        return 0;
    }

    const Parsed p = parse(arguments.mid(1), {"name", "source", "order", "status", "summary", "carrier", "eta", "events"});
    if (!p.error.isEmpty()) {
        err << "parcel: " << p.error << "\n";
        return 1;
    }

    Store store;
    QString error;
    if (!store.load(&error)) {
        err << "parcel: " << error << "\n";
        return 1;
    }

    if (command == "list") {
        if (p.options.contains("json")) {
            out << QJsonDocument(store.parcels()).toJson();
        } else {
            for (const auto &value : store.parcels()) {
                const QJsonObject o = value.toObject();
                out << o.value("number").toString() << "\t" << o.value("status").toString()
                    << (o.value("archived").toBool() ? " (archived)" : "") << "\t"
                    << o.value("name").toString() << "\t" << o.value("summary").toString() << "\n";
            }
        }
        return 0;
    }

    if (command == "removed") {
        if (p.options.contains("json")) {
            out << QJsonDocument(store.removed()).toJson();
        } else {
            for (const auto &value : store.removed())
                out << value.toObject().value("number").toString() << "\t" << value.toObject().value("order").toString()
                    << "\n";
        }
        return 0;
    }

    if (p.words.size() != 1) {
        err << "parcel: " << command << " takes one tracking number\n" << usage;
        return 1;
    }
    const QString number = p.words.first();

    if (command == "add") {
        const QString source = p.options.value("source", "manual");
        if (!QStringList{"manual", "aliexpress", "amazon"}.contains(source)) {
            err << "parcel: unknown source " << source << "\n";
            return 1;
        }
        // A refresh adds shop parcels; one the user removed stays removed.
        // Adding a number by hand brings it back.
        if (source != "manual" && store.wasRemoved(number, p.options.value("order"))) {
            err << "parcel: " << number << " was removed by the user; leave it out\n";
            return 1;
        }
        if (source == "manual")
            store.forget(number);
        if (!store.add(number, p.options.value("name"), source, p.options.value("order"))) {
            err << "parcel: empty tracking number\n";
            return 1;
        }
    } else if (command == "update") {
        QJsonObject fields;
        for (const QString key : {"status", "summary", "carrier", "eta", "name"})
            if (p.options.contains(key))
                fields.insert(key, p.options.value(key));
        if (fields.contains("status") && !Store::statuses().contains(fields.value("status").toString())) {
            err << "parcel: status must be one of " << Store::statuses().join(", ") << "\n";
            return 1;
        }
        if (p.options.contains("events")) {
            const QJsonDocument events = QJsonDocument::fromJson(p.options.value("events").toUtf8());
            if (!events.isArray()) {
                err << "parcel: --events must be a JSON array\n";
                return 1;
            }
            fields.insert("events", events.array());
        }
        if (!store.update(number, fields)) {
            err << "parcel: " << number << " is not tracked; add it first\n";
            return 1;
        }
    } else if (command == "archive" || command == "unarchive") {
        if (!store.setArchived(number, command == "archive")) {
            err << "parcel: " << number << " is not tracked\n";
            return 1;
        }
    } else if (command == "remove") {
        if (!store.remove(number)) {
            err << "parcel: " << number << " is not tracked\n";
            return 1;
        }
    } else {
        err << "parcel: unknown command " << command << "\n" << usage;
        return 1;
    }

    if (!store.save(&error)) {
        err << "parcel: " << error << "\n";
        return 1;
    }
    out << "ok\n";
    return 0;
}
