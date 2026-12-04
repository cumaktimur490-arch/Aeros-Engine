#ifndef AEROS_APP_EXPORT_H
#define AEROS_APP_EXPORT_H

#include <string>

bool saveScreenshotPNG(const std::string& path);
bool saveScreenshotBMP(const std::string& path);
std::string generateTimestampFilename(const std::string& prefix, const std::string& ext);
bool exportForcesCSV(const std::string& path);

#endif // AEROS_APP_EXPORT_H
