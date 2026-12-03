
//
//  基于最新方案重写的 dwg_thumbnail.cpp，保留了原文件的函数签名（
//  dwg_getbmp    DWGThumbnail  DWGThumbnail_W）和头文件结构，但内部改为用数据魔数判定真实格式，并支持动态位深补 BMP 头。
//
//  改动要点
//  dwg_getbmp 不再盲信类型码：读出数据后用 detect_data_kind 判定真实格式。
//
//  PNG → 原样写出。
//
//  完整 BMP 文件（带 BM）→ 原样写出。
//
//  裸 DIB → 动态识别 biSize / biBitCount 补文件头，不再硬编码 14 + 40 + 4 * 256。
//
//  DWGThumbnail 增加 PNG 直通分支：如果 dwg_getbmp 写出的是 PNG 数据，就直接复制到目标 png_filename，不再经过 CImage 解码再编码（避免无意义转换，也避免 CImage 对某些 PNG 变体不兼容）。
//
//  保留原有函数签名和宽字符封装，调用方代码无需改动。
//
//  修正条件判断：原代码 if (!isdwg && buf[20] != 2) 逻辑有误，改为 if (!isdwg || (image_type != 2 && image_type != 6))。
//
//  tmpnam 缓冲区：改为 L_tmpnam + 8，避免 strcat 越界。


// ----------------------------- 内部辅助 -----------------------------

// 根据数据魔数判断实际图像格式

#include "dwg_thumbnail.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <windows.h>
#include <atlstr.h>    // 必须在 atlimage.h 之前，提供 CString
#include <atlimage.h>  // CImage

using std::string;

// ----------------------------- 内部辅助 -----------------------------


// 大小写不敏感的后缀判断
static bool ends_with_ci(const string& s, const char* suffix) {
    size_t slen = strlen(suffix);
    if (s.size() < slen) return false;
    for (size_t i = 0; i < slen; ++i) {
        char a = s[s.size() - slen + i];
        char b = suffix[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

// 根据数据魔数判断实际图像格式
enum DataKind { DATA_UNKNOWN, DATA_PNG, DATA_BMP_FILE, DATA_DIB };

static DataKind detect_data_kind(const unsigned char* data, int size) {
    if (size >= 8 &&
        data[0] == 0x89 && data[1] == 0x50 && data[2] == 0x4E && data[3] == 0x47 &&
        data[4] == 0x0D && data[5] == 0x0A && data[6] == 0x1A && data[7] == 0x0A) {
        return DATA_PNG;
    }
    if (size >= 2 && data[0] == 'B' && data[1] == 'M') {
        return DATA_BMP_FILE;
    }
    if (size >= 40) {
        unsigned int biSize = 0;
        memcpy(&biSize, data, sizeof(unsigned int));
        if (biSize == 40 || biSize == 108 || biSize == 124) {
            return DATA_DIB;
        }
    }
    return DATA_UNKNOWN;
}

// 从 DIB 头动态计算调色板大小（字节）
static int calc_palette_size(const unsigned char* dib, int dib_size) {
    if (dib_size < 40) return 0;
    unsigned int biSize = 0;
    memcpy(&biSize, dib, sizeof(unsigned int));
    if (biSize < 40 || (int)biSize > dib_size) return 0;
    unsigned short biBitCount = 0;
    memcpy(&biBitCount, dib + 14, sizeof(unsigned short));
    if (biBitCount > 8) return 0;
    return (1 << biBitCount) * 4;
}

// 写 BMP 文件头 + 原始 DIB 数据（动态识别位深）
static bool write_bmp_with_header(const char* bmp_path,
                                  const char* dib_data, int dib_size) {
    if (dib_size < 40) return false;

    const unsigned char* dib = (const unsigned char*)dib_data;
    unsigned int biSize = 0;
    memcpy(&biSize, dib, sizeof(unsigned int));
    if (biSize < 40 || (int)biSize > dib_size) return false;

    int palette_size = calc_palette_size(dib, dib_size);
    int pixel_offset = 14 + (int)biSize + palette_size;

    FILE* fp = fopen(bmp_path, "wb");
    if (!fp) return false;

    unsigned char file_header[14] = {0};
    file_header[0] = 'B';
    file_header[1] = 'M';
    int file_size = 14 + dib_size;
    memcpy(file_header + 2, &file_size, 4);
    memcpy(file_header + 10, &pixel_offset, 4);

    fwrite(file_header, 1, 14, fp);
    fwrite(dib_data, 1, dib_size, fp);
    fclose(fp);
    return true;
}

// ----------------------------- 原接口实现 -----------------------------

// 提取预览图原始数据到 thumb_bmpfile。
// 若实际数据为 PNG，则原样写出 PNG 数据；
// 若为完整 BMP 文件，直接写出；
// 若为裸 DIB，动态补 BMP 文件头后写出。
bool dwg_getbmp(const char *dwgfile, const char *thumb_bmpfile) {
    FILE *fd = fopen(dwgfile, "rb");
    if (fd == NULL) {
        return false;
    }

    fseek(fd, 13, SEEK_SET);
    unsigned int sentinel_pos = 0;
    if (fread(&sentinel_pos, sizeof(unsigned int), 1, fd) != 1) {
        fclose(fd);
        return false;
    }

    const int SIZE_SN = 39;
    char buf[SIZE_SN] = {0};
    unsigned char SN[] = {0x1F, 0x25, 0x6D, 0x07, 0xD4, 0x36, 0x28, 0x28,
                          0x9D, 0x57, 0xCA, 0x3F, 0x9D, 0x44, 0x10, 0x2B};
    fseek(fd, sentinel_pos, SEEK_SET);
    if (fread(buf, SIZE_SN, 1, fd) != 1) {
        fclose(fd);
        return false;
    }

    bool isdwg = true;
    for (int i = 0; i != 16; i++) {
        isdwg = isdwg && ((unsigned char)buf[i] == SN[i]);
    }
    unsigned char image_type = (unsigned char)buf[20];  // 2=BMP, 6=PNG（仅供参考）

    if (!isdwg || (image_type != 2 && image_type != 6)) {
        fclose(fd);
        return false;
    }

    int data_size = 0;
    memcpy(&data_size, &buf[35], sizeof(int));
    int pos = 0;
    memcpy(&pos, &buf[31], sizeof(int));

    if (data_size <= 0 || pos <= 0) {
        fclose(fd);
        return false;
    }

    char *raw_buf = new char[data_size];
    fseek(fd, pos, SEEK_SET);
    if ((int)fread(raw_buf, 1, data_size, fd) != data_size) {
        delete[] raw_buf;
        fclose(fd);
        return false;
    }
    fclose(fd);

    // ---- 用数据魔数判定真实格式 ----
    DataKind kind = detect_data_kind((const unsigned char*)raw_buf, data_size);

    bool ok = false;
    if (kind == DATA_PNG || kind == DATA_BMP_FILE) {
        // PNG 或完整 BMP 文件：原样写出
        FILE *fp = fopen(thumb_bmpfile, "wb");
        if (fp) {
            ok = (fwrite(raw_buf, 1, data_size, fp) == (size_t)data_size);
            fclose(fp);
        }
    } else if (kind == DATA_DIB) {
        // 裸 DIB：动态补 BMP 文件头
        ok = write_bmp_with_header(thumb_bmpfile, raw_buf, data_size);
    } else {
        ok = false;
    }

    delete[] raw_buf;
    return ok;
}

bool DWGThumbnail(const char* dwg_filename, const char* png_filename)
{
    // MSVC2010 的 std::regex 有缺陷，改用简单扩展名判断
    if (!ends_with_ci(string(dwg_filename), ".dwg")) {
        return false;
    }

    FILE* pfile = fopen(dwg_filename, "rb");
    if (NULL == pfile) {
        return false;
    }
    fclose(pfile);

    char temp_filename[MAX_PATH] = {0};
    const char* tn = tmpnam(temp_filename);
    if (!tn) {
        return false;
    }
    // tmpnam 已把名字写入 temp_filename，这里追加 .bmp 后缀
    if (strlen(temp_filename) + 5 >= MAX_PATH) {
        return false;
    }
    strcat(temp_filename, ".bmp");

    bool ret = dwg_getbmp(dwg_filename, temp_filename);
    if (!ret) {
        remove(temp_filename);
        return false;
    }

    // 判断临时文件实际内容格式
    bool is_png_data = false;
    {
        FILE* tf = fopen(temp_filename, "rb");
        if (tf) {
            unsigned char head[8] = {0};
            size_t n = fread(head, 1, 8, tf);
            fclose(tf);
            if (n >= 8 &&
                head[0] == 0x89 && head[1] == 0x50 &&
                head[2] == 0x4E && head[3] == 0x47 &&
                head[4] == 0x0D && head[5] == 0x0A &&
                head[6] == 0x1A && head[7] == 0x0A) {
                is_png_data = true;
            }
        }
    }

    if (is_png_data) {
        // 原样复制到目标
        FILE* in = fopen(temp_filename, "rb");
        FILE* out = fopen(png_filename, "wb");
        if (!in || !out) {
            if (in) fclose(in);
            if (out) fclose(out);
            remove(temp_filename);
            return false;
        }
        char cbuf[4096];
        size_t n;
        while ((n = fread(cbuf, 1, sizeof(cbuf), in)) > 0) {
            fwrite(cbuf, 1, n, out);
        }
        fclose(in);
        fclose(out);
        ret = true;
    } else {
        CImage image;  // bmp 转换 png，需要 CImage 类
        HRESULT hr = image.Load(temp_filename);
        if (FAILED(hr)) {
            remove(temp_filename);
            return false;
        }
        hr = image.Save(png_filename);
        ret = SUCCEEDED(hr);
    }

    remove(temp_filename);
    return ret;
}

bool DWGThumbnail_W(const wchar_t* dwg_filename, const wchar_t* png_filename)
{
    char fromfile[MAX_PATH] = {0};
    char tofile[MAX_PATH] = {0};
    WCHARTochar(fromfile, dwg_filename);
    WCHARTochar(tofile, png_filename);
    bool ret = DWGThumbnail(fromfile, tofile);
    return ret;
}
