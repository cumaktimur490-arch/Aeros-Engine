#ifndef AEROS_APP_DEBUG_H
#define AEROS_APP_DEBUG_H

#include <string>

extern std::string g_debugModelPath;
extern std::string g_debugGLInfo;
extern int         g_debugMSAA;
extern long long   g_debugFrameCounter;

void collectDebugFacts();
void probeCudaAndLog();
void trackParamChangesForJournal();

#endif // AEROS_APP_DEBUG_H
