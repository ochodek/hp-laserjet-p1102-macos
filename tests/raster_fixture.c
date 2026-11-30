/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <cups/raster.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    int fractional = argc > 3 && strncmp(argv[3], "fractional", 10) == 0;
    int tiny = argc > 3 && strncmp(argv[3], "tiny", 4) == 0;
    int maximum = argc > 3 && strcmp(argv[3], "maximum") == 0;
    int a4_sheet = argc > 3 && strncmp(argv[3], "sheet", 5) == 0;
    cups_raster_t *r = cupsRasterOpen(STDOUT_FILENO,
        fractional || a4_sheet || (tiny && strcmp(argv[3], "tiny-compressed") == 0) ? CUPS_RASTER_WRITE_COMPRESSED : CUPS_RASTER_WRITE);
    int ramp = argc > 3 && strcmp(argv[3], "ramp") == 0;
    int verification = argc > 3 && strcmp(argv[3], "verification") == 0;
    for (int page = 0; page < (ramp || verification || fractional || tiny || maximum || a4_sheet ? 1 : 2); page++) {
        cups_page_header2_t h = {0};
        h.HWResolution[0] = 600;
        h.HWResolution[1] = 600;
        h.PageSize[0] = 297; h.PageSize[1] = 420;
        h.ImagingBoundingBox[0] = h.ImagingBoundingBox[1] = 12;
        h.ImagingBoundingBox[2] = 285; h.ImagingBoundingBox[3] = 408;
        h.cupsWidth = 2275; h.cupsHeight = 3300 - page;
        if (tiny) { h.cupsWidth = 8; h.cupsHeight = 4; }
        if (maximum) {
            h.PageSize[0] = h.ImagingBoundingBox[2] = 612;
            h.PageSize[1] = h.ImagingBoundingBox[3] = 1008;
            h.ImagingBoundingBox[0] = h.ImagingBoundingBox[1] = 0;
            h.cupsWidth = 5100; h.cupsHeight = 8400;
        }
        if (a4_sheet) {
            /* ISO A4 has fractional point dimensions. The RIP can retain
               the PPD printable box even when it supplies the whole sheet. */
            h.cupsPageSize[0] = 595.276f; h.cupsPageSize[1] = 841.890f;
            h.PageSize[0] = 595; h.PageSize[1] = 842;
            h.ImagingBoundingBox[0] = h.ImagingBoundingBox[1] = 16;
            h.ImagingBoundingBox[2] = 578; h.ImagingBoundingBox[3] = 825;
            h.cupsImagingBBox[0] = h.cupsImagingBBox[1] = 16.25f;
            h.cupsImagingBBox[2] = 578.75f; h.cupsImagingBBox[3] = 825.75f;
            h.cupsWidth = 4961; h.cupsHeight = 7015;
            if (strcmp(argv[3], "sheet-legacy") == 0) {
                memset(h.cupsPageSize, 0, sizeof(h.cupsPageSize));
                memset(h.cupsImagingBBox, 0, sizeof(h.cupsImagingBBox));
            }
            if (strcmp(argv[3], "sheet-pwg") == 0) {
                h.cupsWidth = 4960; h.PageSize[1] = 841;
                h.ImagingBoundingBox[0] = h.ImagingBoundingBox[1] = 0;
                h.ImagingBoundingBox[2] = 595; h.ImagingBoundingBox[3] = 841;
                memset(h.cupsPageSize, 0, sizeof(h.cupsPageSize));
                memset(h.cupsImagingBBox, 0, sizeof(h.cupsImagingBBox));
            }
            if (strcmp(argv[3], "sheet-oversize-box") == 0) {
                h.ImagingBoundingBox[0] = h.ImagingBoundingBox[1] = 4;
                h.ImagingBoundingBox[2] = 591; h.ImagingBoundingBox[3] = 838;
                memset(h.cupsImagingBBox, 0, sizeof(h.cupsImagingBBox));
                h.cupsWidth = 4892; h.cupsHeight = 6950;
            }
            if (strcmp(argv[3], "sheet-partial") == 0) h.cupsHeight -= 20;
            if (strcmp(argv[3], "sheet-too-wide") == 0) h.cupsWidth += 8;
            if (strcmp(argv[3], "sheet-spurious-box") == 0) h.cupsImagingBBox[2] = 70;
        }
        if (fractional) {
            h.ImagingBoundingBox[0] = h.ImagingBoundingBox[1] = 16;
            h.ImagingBoundingBox[2] = 280; h.ImagingBoundingBox[3] = 403;
            h.cupsImagingBBox[0] = h.cupsImagingBBox[1] = 16.25;
            h.cupsImagingBBox[2] = 280.75; h.cupsImagingBBox[3] = 403.75;
            h.cupsWidth = 2204; h.cupsHeight = 3229;
            if (strcmp(argv[3], "fractional-nan") == 0) h.cupsImagingBBox[0] = NAN;
            if (strcmp(argv[3], "fractional-infinity") == 0) h.cupsImagingBBox[2] = INFINITY;
            if (strcmp(argv[3], "fractional-outside") == 0) h.cupsImagingBBox[2] = 298;
            if (strcmp(argv[3], "fractional-inverted") == 0) h.cupsImagingBBox[0] = 281;
        }
        if (argc == 9) {
            h.PageSize[0] = (unsigned)atoi(argv[4]); h.PageSize[1] = (unsigned)atoi(argv[5]);
            h.ImagingBoundingBox[2] = h.PageSize[0] - 12; h.ImagingBoundingBox[3] = h.PageSize[1] - 12;
            h.cupsWidth = 1200; h.cupsHeight = 1200;
            h.cupsMediaType = (unsigned)atoi(argv[6]); h.MediaPosition = (unsigned)atoi(argv[7]);
            h.cupsCompression = (unsigned)atoi(argv[8]);
        }
        h.cupsBitsPerColor = h.cupsBitsPerPixel = atoi(argv[1]);
        h.cupsColorSpace = atoi(argv[2]);
        h.cupsNumColors = 1;
        h.cupsBytesPerLine = (h.cupsWidth * h.cupsBitsPerPixel + 7) / 8;
        h.NumCopies = page + 1;
        if (ramp || verification) h.cupsCompression = 401; /* HP FastRes 600. */
        if (!cupsRasterWriteHeader2(r, &h)) return 1;
        unsigned char *row = malloc(h.cupsBytesPerLine);
        for (unsigned y = 0; y < h.cupsHeight; y++) {
            memset(row, h.cupsColorSpace == CUPS_CSPACE_W ? 255 : 0, h.cupsBytesPerLine);
            if ((maximum || a4_sheet) &&
                (y == 0 || y == h.cupsHeight - 1 || y == h.cupsHeight / 2)) {
                const unsigned marks[] = {0, h.cupsWidth / 2, h.cupsWidth - 1};
                for (unsigned i = 0; i < 3; i++) {
                    unsigned x = marks[i];
                    if (h.cupsBitsPerPixel == 8) row[x] ^= 255;
                    else row[x / 8] ^= 0x80 >> (x % 8);
                }
            }
            if (a4_sheet && h.cupsBitsPerPixel == 8 &&
                y >= h.cupsHeight / 4 && y < h.cupsHeight / 4 + 80)
                memset(row + h.cupsWidth / 4, h.cupsColorSpace == CUPS_CSPACE_W ? 127 : 128, 80);
            if (a4_sheet && h.cupsBitsPerPixel == 8 &&
                y >= h.cupsHeight / 4 && y < h.cupsHeight / 4 + 140) {
                for (unsigned x = h.cupsWidth / 4 + 90; x < h.cupsWidth / 4 + 230; x++)
                    if ((x + y) % 2) row[x] ^= 255;
            }
            if (a4_sheet && h.cupsBitsPerPixel == 8 &&
                (y == 0 || y == h.cupsHeight - 1 || y == h.cupsHeight / 2)) {
                unsigned black = h.cupsColorSpace == CUPS_CSPACE_W ? 0 : 255;
                memset(row, black, 16);
                memset(row + h.cupsWidth / 2, black, 16);
                memset(row + h.cupsWidth - 16, black, 16);
            }
            if (fractional && h.cupsBitsPerPixel == 8 && (y == 0 || y == h.cupsHeight - 1))
                row[0] = row[h.cupsWidth - 1] = h.cupsColorSpace == CUPS_CSPACE_W ? 0 : 255;
            if ((y >= 10 && y < 20) || y == h.cupsHeight - 1)
                for (unsigned x = 24 + page * 16; x < 40 + page * 16; x++) {
                    if (h.cupsBitsPerPixel == 8)
                        row[x] = h.cupsColorSpace == CUPS_CSPACE_W ? 0 : 255;
                    else
                        row[x / 8] ^= 0x80 >> (x % 8);
                }
            /* 256 constant tones for comparison with a reference driver. */
            if (ramp && h.cupsBitsPerPixel == 8 && y >= 100 && y < 2148)
                for (unsigned x = 100; x < 2148; x++) {
                    unsigned ink = ((y - 100) / 128) * 16 + (x - 100) / 128;
                    row[x] = h.cupsColorSpace == CUPS_CSPACE_W ? 255 - ink : ink;
                }
            /* Held-out varying tones and thin lines, not used to fit calibration. */
            if (verification && h.cupsBitsPerPixel == 8 && y >= 100 && y < 2100)
                for (unsigned x = 100; x < 1700; x++) {
                    unsigned ink = (x * x / 17 + y * y / 23 + ((x / 37) ^ (y / 29)) * 19) & 255;
                    if (x % 97 == 0 || y % 101 == 0) ink = 255;
                    row[x] = h.cupsColorSpace == CUPS_CSPACE_W ? 255 - ink : ink;
                }
            if (cupsRasterWritePixels(r, row, h.cupsBytesPerLine) != h.cupsBytesPerLine)
                return 1;
        }
        free(row);
    }
    cupsRasterClose(r);
    return 0;
}
