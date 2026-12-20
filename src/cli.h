#pragma once

#include <QStringList>

// Commands that need no window: `fontmix list` and `fontmix mix ...`.
// Arguments are the application's (program name first). Returns the exit code.
int runCli(const QStringList &arguments);
