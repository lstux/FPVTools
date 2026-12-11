#pragma once
#include "FS.h"
class SDMMCFS {
public:
    bool setPins(int clk, int cmd, int d0);
    bool begin(const char *mount = "/sdcard", bool mode1bit = false);
    File open(const char *path, const char *mode = FILE_READ);
    bool exists(const char *path);
    bool mkdir(const char *path);
};
extern SDMMCFS SD_MMC;
