/*
 * make-ico —— 把多张 PNG 打包成 Windows ICO（构建期工具，不随包发布）。
 *
 * 采用 PNG 压缩帧（Vista 起支持），因此不需要任何图像库：
 *   ICONDIR(6) + N × ICONDIRENTRY(16) + 各帧 PNG 原始字节
 *
 * 单帧 ICO 会让任务栏（32 px）、资源管理器（48 px）去缩放 256 px 那一张，
 * 边缘发虚；所以这里按传入顺序逐帧写入，由 Explorer 按需挑最近的一档。
 *
 * 用法：make-ico <output.ico> <input.png> [<input.png> ...]（1–16 帧）
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RH_ICO_MAX_FRAMES 16

static const unsigned char png_signature[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };

static void put_u16le(unsigned char *p, uint16_t v)
{
    p[0] = (unsigned char)(v & 0xffu);
    p[1] = (unsigned char)((v >> 8) & 0xffu);
}

static void put_u32le(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v & 0xffu);
    p[1] = (unsigned char)((v >> 8) & 0xffu);
    p[2] = (unsigned char)((v >> 16) & 0xffu);
    p[3] = (unsigned char)((v >> 24) & 0xffu);
}

static uint32_t read_u32be(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static unsigned char *read_file(const char *path, size_t *out_size)
{
    FILE *fp = fopen(path, "rb");
    if (fp == NULL)
        return NULL;

    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    long size = ftell(fp);
    if (size <= 0 || fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }

    unsigned char *data = (unsigned char *)malloc((size_t)size);
    if (data == NULL) {
        fclose(fp);
        return NULL;
    }
    if (fread(data, 1, (size_t)size, fp) != (size_t)size) {
        free(data);
        fclose(fp);
        return NULL;
    }
    fclose(fp);
    *out_size = (size_t)size;
    return data;
}

typedef struct {
    unsigned char *png;
    size_t size;
    uint32_t width;
    uint32_t height;
} Frame;

static void free_frames(Frame *frames, int count)
{
    for (int i = 0; i < count; i++)
        free(frames[i].png);
}

int main(int argc, char **argv)
{
    if (argc < 3 || argc > RH_ICO_MAX_FRAMES + 2) {
        fprintf(stderr,
                "usage: make-ico <output.ico> <input.png> [<input.png> ...] "
                "(1-%d frames)\n",
                RH_ICO_MAX_FRAMES);
        return 2;
    }

    const int count = argc - 2;
    Frame frames[RH_ICO_MAX_FRAMES];
    memset(frames, 0, sizeof frames);

    for (int i = 0; i < count; i++) {
        const char *path = argv[i + 2];
        size_t png_size = 0;
        unsigned char *png = read_file(path, &png_size);
        if (png == NULL) {
            fprintf(stderr, "make-ico: cannot read %s\n", path);
            free_frames(frames, i);
            return 1;
        }
        if (png_size < 33 || memcmp(png, png_signature, sizeof png_signature) != 0) {
            fprintf(stderr, "make-ico: %s is not a PNG file\n", path);
            free(png);
            free_frames(frames, i);
            return 1;
        }

        /* IHDR 紧随签名：长度(4) + "IHDR"(4) + width(4) + height(4) */
        const uint32_t width = read_u32be(png + 16);
        const uint32_t height = read_u32be(png + 20);
        /* ICO 目录项只有 1 字节存尺寸（256 记作 0），再大无法表示。 */
        if (width == 0 || height == 0 || width > 256 || height > 256) {
            fprintf(stderr, "make-ico: %s is %ux%u, ICO frames must be <= 256x256\n",
                    path, width, height);
            free(png);
            free_frames(frames, i);
            return 1;
        }

        frames[i].png = png;
        frames[i].size = png_size;
        frames[i].width = width;
        frames[i].height = height;
    }

    unsigned char header[6 + RH_ICO_MAX_FRAMES * 16];
    memset(header, 0, sizeof header);
    put_u16le(header + 2, 1);                  /* type: icon */
    put_u16le(header + 4, (uint16_t)count);    /* image count */

    const size_t header_size = 6 + (size_t)count * 16;
    uint32_t offset = (uint32_t)header_size;
    for (int i = 0; i < count; i++) {
        unsigned char *entry = header + 6 + (size_t)i * 16;
        entry[0] = (unsigned char)(frames[i].width >= 256 ? 0 : frames[i].width);
        entry[1] = (unsigned char)(frames[i].height >= 256 ? 0 : frames[i].height);
        entry[2] = 0;                          /* color count：真彩色为 0 */
        entry[3] = 0;                          /* reserved */
        put_u16le(entry + 4, 1);               /* color planes */
        put_u16le(entry + 6, 32);              /* bits per pixel */
        put_u32le(entry + 8, (uint32_t)frames[i].size);
        put_u32le(entry + 12, offset);
        offset += (uint32_t)frames[i].size;
    }

    FILE *out = fopen(argv[1], "wb");
    if (out == NULL) {
        fprintf(stderr, "make-ico: cannot write %s\n", argv[1]);
        free_frames(frames, count);
        return 1;
    }

    int ok = fwrite(header, 1, header_size, out) == header_size;
    for (int i = 0; ok && i < count; i++) {
        ok = fwrite(frames[i].png, 1, frames[i].size, out) == frames[i].size;
    }
    fclose(out);
    free_frames(frames, count);

    if (!ok) {
        fprintf(stderr, "make-ico: write failed\n");
        remove(argv[1]);
        return 1;
    }

    printf("make-ico: wrote %d frames to %s\n", count, argv[1]);
    return 0;
}
