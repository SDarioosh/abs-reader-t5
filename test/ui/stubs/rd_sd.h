/* The real rd_sd.h with the books folder moved into the test's work directory (the UI reads
 * RD_SD_BOOKS_DIR with opendir; /sdcard doesn't exist on the host). */
#pragma once
#include "../../../main/storage/rd_sd.h"
#undef RD_SD_BOOKS_DIR
extern const char *rd_test_books_dir;
#define RD_SD_BOOKS_DIR rd_test_books_dir
