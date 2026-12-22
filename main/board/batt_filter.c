#include "batt_filter.h"

int batt_filter_feed(batt_filter_t *f, int raw, bool charging)
{
    if (raw < 0 || raw > 100) {
        return -1;
    }
    if (f->shown < 0 || charging != f->charging) {
        f->shown = raw;
        f->charging = charging;
        return raw;
    }
    /* the way the level is allowed to move, and how far it moved against that */
    const int back = charging ? f->shown - raw : raw - f->shown;
    if (back <= 0 || back >= BATT_JUMP) {
        f->shown = raw;
    }
    return f->shown;
}
