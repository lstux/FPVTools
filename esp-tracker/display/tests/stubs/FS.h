#pragma once
#include <stddef.h>
#include <stdint.h>
#define FILE_READ "r"
#define FILE_WRITE "w"
class File {
public:
    explicit operator bool() const;
    size_t read(uint8_t *buf, size_t n);
    size_t write(const uint8_t *buf, size_t n);
    size_t print(const char *s);
    size_t printf(const char *fmt, ...);
    int readBytes(char *buf, size_t n);
    void flush();
    void close();
};
