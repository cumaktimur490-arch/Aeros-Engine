#ifndef AEROS_APP_PRESIM_H
#define AEROS_APP_PRESIM_H

#include <string>

int runHeadlessPresimCli(const std::string& modelPath, int steps,
                         const std::string& outDir, float speed, bool flagship);

#endif // AEROS_APP_PRESIM_H
