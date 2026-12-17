// PNG -> card format for the preparation mode (see tileprep.h). Uses PNGdec (Larry Bank, Apache-2.0).
#include <PNGdec.h>
#include <new>
#include <string.h>

#include "tilemap.h"
#include "tileprep.h"

namespace {
struct Out {
    uint8_t *raw;
    int rows;
    PNG *png;
};
int drawRow(PNGDRAW *d)
{
    Out *o = (Out *)d->pUser;
    if (d->y < 0 || d->y >= TILE_PX) return 1;
    // big-endian RGB565 straight into the row of the tile file
    o->png->getLineAsRGB565(d, (uint16_t *)(o->raw + (size_t)d->y * TILE_PX * 2), PNG_RGB565_BIG_ENDIAN, 0xffffffff);
    ++o->rows;
    return 1;
}
} // namespace

size_t tilepng_work_size() { return sizeof(PNG); }

bool tilepng_decode(void *work, const uint8_t *data, int len, uint8_t *raw, const char **err)
{
    PNG *png = new (work) PNG();
    bool ok = false;
    *err = "";
    if (png->openRAM(const_cast<uint8_t *>(data), len, drawRow) != PNG_SUCCESS) {
        *err = "pas une image PNG";
    } else if (png->getWidth() != TILE_PX || png->getHeight() != TILE_PX) {
        *err = "image pas en 256x256";
        png->close();
    } else {
        Out o = {raw, 0, png};
        int rc = png->decode(&o, 0);
        png->close();
        if (rc != PNG_SUCCESS) *err = "décodage impossible";
        else if (o.rows != TILE_PX) *err = "image tronquée";
        else ok = true;
    }
    png->~PNG();
    return ok;
}
