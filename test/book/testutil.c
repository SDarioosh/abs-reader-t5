#include "testutil.h"

#include <dirent.h>
#include <errno.h>
#include <png.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

int t_failures;
const char *t_epubs = ".", *t_work = "work";

void t_rm_rf(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0) {
        return;
    }
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (d) {
            struct dirent *de;
            while ((de = readdir(d)) != NULL) {
                if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
                    continue;
                }
                char sub[1024];
                snprintf(sub, sizeof(sub), "%s/%s", path, de->d_name);
                t_rm_rf(sub);
            }
            closedir(d);
        }
        rmdir(path);
    } else {
        unlink(path);
    }
}

void t_mkdir_p(const char *path)
{
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            mkdir(tmp, 0777);
            *p = '/';
        }
    }
    mkdir(tmp, 0777);
}

void t_setup(int argc, char **argv)
{
    if (argc > 1) {
        t_epubs = argv[1];
    }
    if (argc > 2) {
        t_work = argv[2];
    }
    t_rm_rf(t_work);
    t_mkdir_p(t_work);
}

int t_convert(const char *name, char *cache_dir, size_t cap, char *err, size_t err_len)
{
    char epub[1024];
    snprintf(epub, sizeof(epub), "%s/%s", t_epubs, name);
    snprintf(cache_dir, cap, "%s/%s.cache", t_work, name);
    return rd_book_convert(epub, cache_dir, NULL, NULL, err, err_len);
}

rd_book_t *t_open(const char *name, char *cache_dir, size_t cap)
{
    char err[128] = "";
    if (t_convert(name, cache_dir, cap, err, sizeof(err)) != 0) {
        fprintf(stderr, "convert %s: %s\n", name, err);
        return NULL;
    }
    return rd_book_open(cache_dir);
}

double t_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

int t_write_png(const char *path, const uint8_t *img, int w, int h)
{
    FILE *f = fopen(path, "wb");
    if (!f) {
        return -1;
    }
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png ? png_create_info_struct(png) : NULL;
    if (!png || !info || setjmp(png_jmpbuf(png))) {
        png_destroy_write_struct(&png, &info);
        fclose(f);
        return -1;
    }
    png_init_io(png, f);
    png_set_IHDR(png, info, (png_uint_32)w, (png_uint_32)h, 8, PNG_COLOR_TYPE_GRAY, PNG_INTERLACE_NONE,
                 PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    for (int y = 0; y < h; y++) {
        png_write_row(png, (png_const_bytep)(img + (size_t)y * (size_t)w));
    }
    png_write_end(png, NULL);
    png_destroy_write_struct(&png, &info);
    fclose(f);
    return 0;
}

rd_page_geom_t t_geom(void)
{
    return (rd_page_geom_t){.width = 540, .height = 960, .footer_height = 36};
}
