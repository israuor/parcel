#pragma once

#include <QStringList>
#include <QTextStream>

// The commands that need no window: `parcel list`, `add`, `update` and
// `remove`. A refresh has Claude call them, so what it finds lands in the
// same file the window shows. Returns the exit code, or -1 when the
// arguments ask for the window instead.
namespace Cli {
bool wantsWindow(const QStringList &arguments);
int run(const QStringList &arguments, QTextStream &out, QTextStream &err);
} // namespace Cli
